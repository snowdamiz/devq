import Foundation
import Security

// Only these typed fields are encoded. The local cache key never leaves the Mac.
struct JevState: Encodable, Equatable {
  let tool, operation: String
  let peakMiB, peakCPUPercent: Int
  let spawnedChildren: Bool

  static let tools = Set("""
    bun node deno tsgo tsc go cargo rustc javac java gradle swift swiftc swift-frontend xcodebuild clang clang++ ld git cmake python python3 pytest ruby rspec dotnet esbuild vite webpack eslint biome ffmpeg gcc g++ zig docker wasm-opt browser other
    """.split(separator: " ").map(String.init))
  static let operations = Set("build test check compile lint install fetch clone run bundle typecheck format link evaluate unknown headless".split(separator: " ").map(String.init))

  static func parse(_ line: Substring) -> (String, Self)? {
    let c = line.split(separator: " ")
    guard c.count == 6, c[0].utf8.count == 16,
      c[0].allSatisfy({ $0.isHexDigit }), c[0] != "0000000000000000",
      tools.contains(String(c[1])), operations.contains(String(c[2])),
      let mem = Int(c[3]), (0...16777216).contains(mem), mem % 32 == 0,
      let cpu = Int(c[4]), (0...102400).contains(cpu), cpu % 25 == 0,
      c[5] == "0" || c[5] == "1"
    else { return nil }
    return (String(c[0]), Self(tool: String(c[1]), operation: String(c[2]), peakMiB: mem,
                              peakCPUPercent: cpu, spawnedChildren: c[5] == "1"))
  }
}

enum JevKind: String, Codable { case memory, cpu, routine, uncertain }

struct JevResult {
  let kind: JevKind
  let confidence: Double
  let tokens: Int
}

enum JevError: String, Error {
  case key = "Check your TypeSafe API key."
  case credit = "Add credits in TypeSafe Billing."
  case busy = "Rate limited. Retrying later."
  case unavailable = "Jev unavailable. Local scheduling continues."
  case format = "Unexpected Jev response. Local scheduling continues."
  case keychain = "Couldn’t access the login keychain."
  case storage = "Couldn’t update private DevQ data."
  case limit = "Daily limit reached. Resumes at midnight UTC."
}

private final class NoRedirect: NSObject, URLSessionTaskDelegate {
  func urlSession(_ session: URLSession, task: URLSessionTask,
                  willPerformHTTPRedirection response: HTTPURLResponse, newRequest request: URLRequest,
                  completionHandler: @escaping (URLRequest?) -> Void) {
    completionHandler(nil)
  }
}

struct JevAPI {
  private struct Question: Encodable {
    let type = "choice"
    let instructions = """
      Classify the likely near-term resource bottleneck of a background developer process.
      This is an early sample. CPU 100 means one logical core. Use the operation and tool as context.
      Choose uncertain when evidence is weak or mixed.
      """
    let criteria = [
      "memory": "Likely to grow to a large memory footprint, even if the initial sample is small.",
      "cpu": "Likely to sustain at least one busy core without large memory growth.",
      "routine": "Likely a lightweight or mostly waiting worker.",
      "uncertain": "Insufficient evidence or unclear dominant resource."
    ]
  }
  private struct Request: Encodable {
    let state: JevState
    let model = "jev-latest"
    let questions = ["resource": Question()]
  }
  private struct Response: Decodable {
    struct Answer: Decodable {
      let type: String
      let choice: JevKind
      let confidence: Double
      let probabilities: [String: Double]
    }
    struct Usage: Decodable { let input_tokens: Int }
    let model: String
    let answers: [String: Answer]
    let usage: Usage
  }

  private static let session: URLSession = {
    let config = URLSessionConfiguration.ephemeral
    config.urlCache = nil
    config.httpCookieStorage = nil
    config.urlCredentialStorage = nil
    config.timeoutIntervalForRequest = 6
    config.timeoutIntervalForResource = 10
    return URLSession(configuration: config, delegate: NoRedirect(), delegateQueue: nil)
  }()

  static func request(_ state: JevState, key: String) throws -> URLRequest {
    guard !key.isEmpty, key.utf8.count <= 1024, key.utf8.allSatisfy({ (33...126).contains($0) })
    else { throw JevError.key }
    var request = URLRequest(url: URL(string: "https://api.typesafe.ai/v1/systemone")!)
    request.httpMethod = "POST"
    request.setValue("Bearer " + key, forHTTPHeaderField: "Authorization")
    request.setValue("application/json", forHTTPHeaderField: "Content-Type")
    request.httpBody = try JSONEncoder().encode(Request(state: state))
    return request
  }

  static func decode(_ data: Data, status: Int) throws -> JevResult {
    switch status {
    case 200: break
    case 401, 403: throw JevError.key
    case 402: throw JevError.credit
    case 429: throw JevError.busy
    default: throw JevError.unavailable
    }
    guard data.count <= 65536, let response = try? JSONDecoder().decode(Response.self, from: data),
      response.model.hasPrefix("jev-"), response.usage.input_tokens > 0,
      let answer = response.answers["resource"], answer.type == "choice",
      (0...1).contains(answer.confidence),
      Set(answer.probabilities.keys) == Set(Question().criteria.keys),
      answer.probabilities.values.allSatisfy({ (0...1).contains($0) }),
      abs(answer.probabilities.values.reduce(0, +) - 1) < 0.02,
      let p = answer.probabilities[answer.choice.rawValue], p == answer.probabilities.values.max()
    else { throw JevError.format }
    return JevResult(kind: answer.choice, confidence: min(p, answer.confidence),
                     tokens: response.usage.input_tokens)
  }

  static func classify(_ state: JevState, key: String) async throws -> JevResult {
    let (data, response) = try await session.data(for: request(state, key: key))
    return try decode(data, status: (response as? HTTPURLResponse)?.statusCode ?? 0)
  }
}

enum JevKey {
  static let item: [String: Any] = [
    kSecClass as String: kSecClassGenericPassword,
    kSecAttrService as String: "local.devq.menu.jev",
    kSecAttrAccount as String: "TypeSafe API key"
  ]
  static func save(_ key: String) throws {
    let values = [kSecValueData as String: Data(key.utf8)]
    var result = SecItemUpdate(item as CFDictionary, values as CFDictionary)
    if result == errSecItemNotFound {
      result = SecItemAdd(item.merging(values) { _, v in v } as CFDictionary, nil)
    }
    guard result == errSecSuccess else { throw JevError.keychain }
  }
  static func read() throws -> String {
    var query = item
    query[kSecReturnData as String] = true
    query[kSecMatchLimit as String] = kSecMatchLimitOne
    var result: CFTypeRef?
    guard SecItemCopyMatching(query as CFDictionary, &result) == errSecSuccess,
      let data = result as? Data, let key = String(data: data, encoding: .utf8), !key.isEmpty
    else { throw JevError.keychain }
    return key
  }
  static func remove() throws {
    let result = SecItemDelete(item as CFDictionary)
    guard result == errSecSuccess || result == errSecItemNotFound else { throw JevError.keychain }
  }
}

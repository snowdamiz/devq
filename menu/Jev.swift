import Foundation
import Security
import CryptoKit

// Only these typed fields are encoded. The local cache key never leaves the Mac.
struct JevState: Encodable, Equatable {
  let tool, operation, parent, launch, origin, behavior, ancestor, entry: String

  // Only validated fixed labels contribute. This is local and never encoded.
  var fingerprint: String {
    let labels = [tool, operation, parent, launch, origin, behavior, ancestor, entry]
    return Data(SHA256.hash(data: Data(labels.joined(separator: " ").utf8))).base64EncodedString()
  }

  var needsReview: Bool { launch == "indirect" || launch == "service" }
  static let parents = ["agent", "shell", "wrapper", "builder", "runtime", "other"]
  static let entries = ["unknown", "test-runner", "type-checker", "language-service", "code-quality",
                        "bundler", "worker-pool", "browser-tool", "script-runner", "command",
                        "compiled-script", "test-suite"]

  static let tools = Set("""
    bun node deno tsgo tsc go cargo rustc javac java gradle swift swiftc swift-frontend xcodebuild clang clang++ ld git cmake python python3 pytest ruby rspec dotnet esbuild vite webpack eslint biome ffmpeg gcc g++ zig docker wasm-opt browser other
    """.split(whereSeparator: \.isWhitespace).map(String.init))
  static let operations = Set("""
    build test check compile lint install fetch clone run bundle typecheck format link evaluate script module unknown
    test-script build-script lint-script automation-script project-script dependency-script
    """.split(whereSeparator: \.isWhitespace).map(String.init))

  var valid: Bool {
    Self.tools.contains(tool) && Self.operations.contains(operation) &&
      Self.parents.contains(parent) && Self.parents.contains(ancestor) && Self.entries.contains(entry) &&
      ["agent", "agent-terminal", "shell", "indirect", "service", "runner"].contains(launch) &&
      ["project", "toolchain", "package", "standalone"].contains(origin) &&
      ["leaf", "children", "network"].contains(behavior)
  }

  static func parse(_ line: Substring) -> (String, Self)? {
    let c = line.split(whereSeparator: \.isWhitespace).map(String.init)
    guard c.count == 9, c[0].utf8.count == 16, c[0] != "0000000000000000",
          c[0].allSatisfy({ $0.isASCII && $0.isHexDigit }) else { return nil }
    let state = Self(tool: c[1], operation: c[2], parent: c[3], launch: c[4], origin: c[5],
                     behavior: c[6], ancestor: c[7], entry: c[8])
    return state.valid ? (c[0], state) : nil
  }
}

enum JevKind: String, Codable {
  case build, browser, worker, server, session, personal, system, uncertain
}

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
      Classify a headless process. Indirect and service launches have no confirmed batch origin.
      Agent means a coding agent ancestor. A builder parent runs development tasks.
      Entry describes the script family. Ancestor is a launcher above the immediate parent.
      Network means an open socket, possibly IPC. A worker pool may serve tests or a live service.
      A runtime alone is weak evidence. Choose uncertain if the broad purpose is unclear.
      """
    let criteria = [
      "build": "Finite build, test, compilation, type check or lint job.",
      "browser": "Browser automation for development or testing.",
      "worker": "Background development task or helper, including project scripts whose exact job is unknown.",
      "server": "Long-running development server, watcher or persistent service for a project.",
      "session": "Interactive user session, coding agent, editor or essential helper for a live session.",
      "personal": "Ordinary personal application or its background helper, unrelated to development.",
      "system": "Operating system process or infrastructure service unrelated to a project.",
      "uncertain": "Insufficient or conflicting evidence to identify the purpose."
    ]
  }
  private struct Request: Encodable {
    let state: JevState
    let model = "jev-latest"
    let questions = ["purpose": Question()]
  }
  // Invalidate decisions when the model, prompt, criteria or encoded fields
  // change. The digest is computed locally over a fixed synthetic example.
  static let probe = JevState(tool: "other", operation: "unknown", parent: "other",
                              launch: "runner", origin: "standalone", behavior: "leaf",
                              ancestor: "other", entry: "unknown")
  static let revision: String = {
    let encoder = JSONEncoder()
    encoder.outputFormatting = [.sortedKeys]
    guard let data = try? encoder.encode(Request(state: probe)) else { return UUID().uuidString }
    return Data(SHA256.hash(data: data)).base64EncodedString()
  }()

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
    guard state.valid else { throw JevError.format }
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
      let answer = response.answers["purpose"], answer.type == "choice",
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

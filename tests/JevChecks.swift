import Foundation

private final class Fake {
  var saved: String?
  var requests: [JevState] = []
  var failure: JevError?
  func worker(_ dir: URL) -> JevLearning {
    JevLearning(directory: dir, classify: { state, token in
      precondition(token == "fixture-value")
      self.requests.append(state)
      if let failure = self.failure { throw failure }
      return JevResult(kind: .memory, confidence: state.tool == "other" ? 0.3 : 0.95, tokens: 77)
    }, readKey: { self.saved! }, saveKey: { self.saved = $0 }, deleteKey: { self.saved = nil })
  }
}

@main
struct JevChecks {
  static func main() async throws {
    let id = "123456789abcdef0"
    let sample = "123456789abcdef0 bun test 96 100 1"
    let (_, state) = JevState.parse(Substring(sample))!
    for line in ["\(id) private test 96 100 1", "\(id) bun project-name 96 100 1",
                 "\(id) bun test 96 101 1", "\(id) bun test 96 100 1 extra"] {
      precondition(JevState.parse(Substring(line)) == nil)
    }
    let r = try JevAPI.request(state, key: "fixture-value")
    precondition(r.url?.absoluteString == "https://api.typesafe.ai/v1/systemone")
    precondition(r.httpMethod == "POST" && r.value(forHTTPHeaderField: "Authorization") == "Bearer fixture-value")
    let body = String(decoding: r.httpBody!, as: UTF8.self)
    precondition(!body.contains(id) && !body.contains("fixture-value"))
    if CommandLine.arguments.count == 2 {
      try r.httpBody!.write(to: URL(fileURLWithPath: CommandLine.arguments[1]))
    }
    let json = try JSONSerialization.jsonObject(with: r.httpBody!) as! [String: Any]
    let publicState = json["state"] as! [String: Any]
    precondition(Set(publicState.keys) == ["tool", "operation", "peakMiB", "peakCPUPercent", "spawnedChildren"])
    let questions = json["questions"] as! [String: [String: Any]]
    precondition(questions["resource"]?["type"] as? String == "choice")
    precondition((try? JevAPI.request(state, key: "bad\nkey")) == nil)
    print("PASS only fixed labels and rounded metrics in Jev request, bearer stays in header")

    let raw = """
      {"model":"jev-1.16.0","usage":{"input_tokens":190,"output_tokens":8},
       "answers":{"resource":{"type":"choice","choice":"memory","confidence":0.94,
       "probabilities":{"cpu":0.01,"routine":0.01,"uncertain":0.03,"memory":0.95}}}}
      """
    let answer = try JevAPI.decode(Data(raw.utf8), status: 200)
    precondition(answer.kind == .memory && answer.confidence == 0.94 && answer.tokens == 190)
    for (code, error) in [(401, JevError.key), (402, .credit), (429, .busy), (503, .unavailable), (302, .unavailable)] {
      do { _ = try JevAPI.decode(Data(raw.utf8), status: code); fatalError() }
      catch let received as JevError { precondition(received == error) }
    }
    for invalid in ["{}", raw.replacingOccurrences(of: "0.94", with: "1.7"),
                    raw.replacingOccurrences(of: "0.95", with: "0.1"),
                    raw.replacingOccurrences(of: "memory", with: "run")] {
      precondition((try? JevAPI.decode(Data(invalid.utf8), status: 200)) == nil)
    }
    print("PASS Choice validation rejects unknown classes, bad distributions, redirects and API errors")

    let dir = FileManager.default.temporaryDirectory.appendingPathComponent(UUID().uuidString)
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: false)
    defer { try? FileManager.default.removeItem(at: dir) }
    func file(_ name: String) -> URL { dir.appendingPathComponent(name) }
    let mock = Fake()
    let worker = mock.worker(dir)
    let t = Int(Date().timeIntervalSince1970)
    try Data("\(id) 200 300 2 60 \(t)\n".utf8).write(to: file("patterns"))
    _ = await worker.start()
    _ = await worker.tick()
    precondition(mock.requests.isEmpty)
    mock.failure = .key
    var status = await worker.connect("fixture-value")
    precondition(!status.enabled && mock.saved == nil && !FileManager.default.fileExists(atPath: file("jev-enabled").path))
    mock.failure = nil
    status = await worker.connect("fixture-value")
    precondition(status.enabled && mock.saved != nil && status.known == 0)
    try Data("\(sample)\n\(sample)\n2222222222222222 other unknown 32 25 0\n".utf8)
      .write(to: file("jev-inbox"))
    status = await worker.tick(now: t)
    precondition(mock.requests.last == state && status.known == 1 && status.pending == 1)
    status = await worker.tick(now: t + 1)
    precondition(status.known == 2 && status.memory == 1 && status.pending == 0)
    let hints = try String(contentsOf: file("jev-hints"))
    precondition(hints == "\(id) m \(t + 30 * 86400)\n")
    let cache = try String(contentsOf: file("jev-v1.json"))
    precondition(!cache.contains("fixture-value") && !cache.contains("bun"))
    print("PASS opt-in, fresh Jev history, deduplication, quiet low confidence and private cache")
    let next = mock.worker(dir)
    _ = await next.start()
    let before = mock.requests.count
    _ = await next.tick(now: t + 2)
    precondition(mock.requests.count == before)
    mock.failure = .busy
    status = await next.tick(now: t + 31 * 86400)
    precondition(status.known == 0 && status.message == JevError.busy.rawValue)
    _ = await next.tick(now: t + 31 * 86400 + 30)
    precondition(mock.requests.count == before + 1)
    mock.failure = nil
    status = await next.tick(now: t + 31 * 86400 + 61)
    precondition(status.known == 1)
    status = await next.disconnect()
    let count = mock.requests.count
    _ = await next.tick()
    precondition(!status.enabled && mock.saved == nil && mock.requests.count == count)
    for name in ["enabled", "inbox", "hints"] {
      precondition(!FileManager.default.fileExists(atPath: file("jev-" + name).path))
    }
    print("PASS restart deduplication, cache expiry, 429 backoff, recovery and disconnect")
    var capped = JevBook()
    capped.refresh(t)
    capped.attempts = JevBook.dailyLimit
    try JSONEncoder().encode(capped).write(to: file("jev-v1.json"))
    let paused = mock.worker(dir)
    let blocked = await paused.connect("fixture-value")
    precondition(!blocked.enabled && mock.requests.count == count && blocked.message == JevError.limit.rawValue)
    capped.refresh(t + 86400)
    precondition(capped.attempts == 0 && capped.tokens == 0)
    print("PASS persisted daily budget caps verification too and resets the next day")

    let queueDir = dir.appendingPathComponent("backlog")
    try FileManager.default.createDirectory(at: queueDir, withIntermediateDirectories: false)
    let feed = queueDir.appendingPathComponent("jev-inbox")
    let backlog = Fake()
    let learning = backlog.worker(queueDir)
    _ = await learning.connect("fixture-value")
    func writeFeed(_ tools: [String]) throws {
      let lines = tools.enumerated().map { index, tool in
        "\(String(format: "%016x", index + 10)) \(tool) unknown 32 25 0"
      }
      try Data((lines.joined(separator: "\n") + "\n").utf8).write(to: feed, options: .atomic)
    }
    try writeFeed(["node", "swiftc", "tsc", "git"])
    status = await learning.tick(now: t)
    precondition(status.known == 1 && backlog.requests.last?.tool == "node")
    let fresh = ["bun", "bun", "bun", "rustc", "clang", "tsgo"]
    let freshRows = fresh.enumerated().map { index, tool in
      "\(String(format: "%016x", index + 50)) \(tool) unknown 32 25 0"
    }
    try Data(freshRows.joined(separator: "\n").utf8).write(to: feed, options: .atomic)
    status = await learning.tick(now: t + 1)
    precondition(backlog.requests.last?.tool == "bun", "live work waited behind departed workers")
    precondition(status.known == 4 && status.pending == 6 && status.tokens == 3 * 77)
    precondition(status.calls == 3 && backlog.requests.count == 3)
    print("PASS one paid request covers three identical live inputs with separate cache entries")
    for i in 2...4 { status = await learning.tick(now: t + i) }
    precondition(backlog.requests.suffix(3).map(\.tool) == ["rustc", "swiftc", "clang"])
    for i in 5...7 { status = await learning.tick(now: t + i) }
    precondition(status.pending == 0 && status.known == 10 && status.calls == 9)
    precondition(backlog.requests.suffix(3).map(\.tool) == ["tsgo", "tsc", "git"])
    let restored = backlog.worker(queueDir)
    _ = await restored.start()
    status = await restored.tick(now: t + 8)
    precondition(status.known == 10 && status.calls == 9 && backlog.requests.count == 9)
    print("PASS new live requests make progress, periodic FIFO drains old work and grouped entries survive restart")

    var cached = JevBook()
    cached.refresh(t)
    let scores: [(JevKind, Double, String?)] = [
      (.cpu, 0.5, nil), (.memory, 0.49, nil), (.uncertain, 0.9, nil), (.routine, 1, nil),
      (.cpu, 0.51, "C"), (.memory, 0.84, "M"), (.cpu, 0.85, "c"), (.memory, 0.99, "m")
    ]
    for (index, value) in scores.enumerated() {
      let entry = JevBook.Entry(kind: value.0, confidence: value.1, expires: t + 500)
      precondition(entry.hint == value.2)
      cached.entries[String(format: "%016x", index + 1)] = entry
    }
    cached.tokens = 99
    cached.attempts = 3
    try JSONEncoder().encode(cached).write(to: file("jev-v1.json"))
    try Data().write(to: file("jev-enabled"))
    try Data("outdated".utf8).write(to: file("jev-hints"))
    let migrated = await backlog.worker(dir).start()
    let hintsAfter = try String(contentsOf: file("jev-hints"))
    precondition(migrated.memory == 2 && migrated.cpu == 2 && migrated.known == 8)
    precondition(migrated.calls == 3 && migrated.tokens == 99 && backlog.requests.count == 9)
    precondition(Set(hintsAfter.split(separator: "\n")) == Set(cached.hints.split(separator: "\n")))
    print("PASS restart republishes both hint tiers without new requests or trusting weak choices")

    let full = dir.appendingPathComponent("full")
    try FileManager.default.createDirectory(at: full, withIntermediateDirectories: false)
    let fullFeed = full.appendingPathComponent("jev-inbox")
    let fullBook = full.appendingPathComponent("jev-v1.json")
    let fullMock = Fake()
    fullMock.saved = "fixture-value"
    var filled = JevBook()
    filled.refresh(t)
    func hex(_ index: Int) -> String { String(format: "%016x", index) }
    for index in 1...JevBook.capacity {
      filled.entries[hex(index)] = JevBook.Entry(kind: .cpu, confidence: 0.7, expires: t + 300 + index)
    }
    try JSONEncoder().encode(filled).write(to: fullBook)
    try Data().write(to: full.appendingPathComponent("jev-enabled"))
    let current = fullMock.worker(full)
    _ = await current.start()
    let live = "\(hex(1)) bun test 128 100 0"
    let incoming = [5001, 5002].map { "\(hex($0)) swiftc compile 64 25 0" }
    try Data(([live] + incoming).joined(separator: "\n").utf8).write(to: fullFeed)
    _ = await current.tick(now: t)
    status = await current.tick(now: t + 1)
    precondition(fullMock.requests.count == 1, "an active cached pattern was evicted and requested again")
    let retained = try JSONDecoder().decode(JevBook.self, from: Data(contentsOf: fullBook))
    precondition(status.known == JevBook.capacity && status.tokens == 77)
    precondition(retained.entries[hex(1)]?.expires == t + 301)
    precondition(retained.entries[hex(2)] == nil && retained.entries[hex(3)] == nil)
    precondition(retained.entries[hex(5001)] != nil && retained.entries[hex(5002)] != nil)
    let relaunched = fullMock.worker(full)
    _ = await relaunched.start()
    _ = await relaunched.tick(now: t + 2)
    precondition(fullMock.requests.count == 1)
    _ = await relaunched.tick(now: t + 302)
    precondition(fullMock.requests.count == 2 && fullMock.requests.last?.tool == "bun")
    print("PASS full cache keeps live patterns through grouped inserts and restart without extending expiry")

    var protected = filled
    var inUse = Set(protected.entries.keys)
    inUse.remove(hex(2))
    inUse.insert(hex(6002))
    let decision = JevResult(kind: .cpu, confidence: 0.75, tokens: 55)
    protected.record(decision, for: [hex(6001), hex(6002)], live: inUse, now: t)
    precondition(protected.entries.keys.count == JevBook.capacity && protected.tokens == 55)
    precondition(Set(protected.entries.keys) == inUse)
    print("PASS a batch larger than available space keeps current results ahead of departed patterns")

    try JSONEncoder().encode(filled).write(to: fullBook)
    let saturated = fullMock.worker(full)
    _ = await saturated.start()
    try Data("\(hex(6003)) git fetch 32 0 0\n\(hex(6004)) bun test 64 75 0".utf8).write(to: fullFeed)
    _ = await saturated.tick(now: t)
    let fullRows = (1...JevBook.capacity).filter { $0 != 1 }.map { "\(hex($0)) node run 32 25 0" }
    try Data((fullRows + ["\(hex(6003)) git fetch 32 0 0"]).joined(separator: "\n").utf8).write(to: fullFeed)
    status = await saturated.tick(now: t + 1)
    precondition(status.pending == 1 && status.calls == 1)
    try Data().write(to: fullFeed)
    status = await saturated.tick(now: t + 2)
    precondition(status.pending == 0 && status.calls == 2)
    print("PASS a fully active cache defers background calls until a slot is available")
  }
}

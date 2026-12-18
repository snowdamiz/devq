import Foundation

private final class Fake {
  var saved: String?
  var requests: [JevState] = []
  var failure: JevError?
  var kind = JevKind.build
  func worker(_ dir: URL) -> JevLearning {
    JevLearning(directory: dir, classify: { state, token in
      precondition(token == "fixture-value")
      self.requests.append(state)
      if let failure = self.failure { throw failure }
      return JevResult(kind: self.kind, confidence: state.tool == "other" ? 0.3 : 0.95, tokens: 77)
    }, readKey: { self.saved! }, saveKey: { self.saved = $0 }, deleteKey: { self.saved = nil })
  }
}

@main
struct JevChecks {
  static func main() async throws {
    let id = "123456789abcdef0"
    let sample = "123456789abcdef0 bun run agent agent project children runtime unknown"
    let (_, state) = JevState.parse(Substring(sample))!
    for op in ["test-script", "build-script", "lint-script", "automation-script", "project-script", "dependency-script"] {
      let line = "\(id) node \(op) runtime runner standalone leaf other unknown"
      precondition(JevState.parse(Substring(line))?.1.operation == op)
    }
    for line in ["\(id) private run agent agent project children runtime unknown", "\(id) bun project-name agent agent project children runtime unknown",
                 "\(id) bun run agent agent /private/path leaf other unknown", "\(id) bun run agent agent project children runtime unknown extra"] {
      precondition(JevState.parse(Substring(line)) == nil)
    }
    for injected in ["\(id) node script runtime runner package leaf private unknown",
                     "\(id) node script runtime runner package leaf other /secret",
                     "\(id) node script runtime wrapper package leaf other unknown"] {
      precondition(JevState.parse(Substring(injected)) == nil)
    }
    let unsafe = JevState(tool: "private", operation: "run", parent: "agent", launch: "agent",
                          origin: "project", behavior: "leaf", ancestor: "other", entry: "unknown")
    precondition((try? JevAPI.request(unsafe, key: "fixture-value")) == nil)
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
    precondition(Set(publicState.keys) == ["tool", "operation", "parent", "launch", "origin", "behavior", "ancestor", "entry"])
    let questions = json["questions"] as! [String: [String: Any]]
    precondition(questions["purpose"]?["type"] as? String == "choice")
    precondition((try? JevAPI.request(state, key: "bad\nkey")) == nil)
    print("PASS only fixed purpose labels in Jev request, bearer stays in header")

    let raw = """
      {"model":"jev-1.16.0","usage":{"input_tokens":190,"output_tokens":8},
       "answers":{"purpose":{"type":"choice","choice":"build","confidence":0.94,
       "probabilities":{"worker":0.01,"browser":0,"server":0,"personal":0.01,"session":0,"system":0,"uncertain":0.03,"build":0.95}}}}
      """
    let answer = try JevAPI.decode(Data(raw.utf8), status: 200)
    precondition(answer.kind == .build && answer.confidence == 0.94 && answer.tokens == 190)
    for (code, error) in [(401, JevError.key), (402, .credit), (429, .busy), (503, .unavailable), (302, .unavailable)] {
      do { _ = try JevAPI.decode(Data(raw.utf8), status: code); fatalError() }
      catch let received as JevError { precondition(received == error) }
    }
    for invalid in ["{}", raw.replacingOccurrences(of: "0.94", with: "1.7"),
                    raw.replacingOccurrences(of: "0.95", with: "0.1"),
                    raw.replacingOccurrences(of: "build", with: "run")] {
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
    try Data("\(sample)\n\(sample)\n2222222222222222 other unknown shell shell standalone leaf builder unknown\n".utf8)
      .write(to: file("jev-inbox-v3"))
    status = await worker.tick(now: t)
    precondition(mock.requests.last == state && status.known == 1 && status.pending == 1)
    status = await worker.tick(now: t + 1)
    precondition(status.known == 2 && status.development == 2 && status.tentative == 1 && status.uncertain == 0 && status.pending == 0)
    let roles = try String(contentsOf: file("jev-roles-v3"))
    precondition(roles == "\(id) b 950 \(t + 30 * 86400)\n")
    let cache = try String(contentsOf: file("jev-purpose-v3.json"))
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
    for name in ["enabled", "inbox-v3", "roles-v3", "apply-v3"] {
      precondition(!FileManager.default.fileExists(atPath: file("jev-" + name).path))
    }
    print("PASS restart deduplication, cache expiry, 429 backoff, recovery and disconnect")
    // Exercise both paid paths from a persisted count at the former cutoff.
    let usageDir = dir.appendingPathComponent("usage")
    try FileManager.default.createDirectory(at: usageDir, withIntermediateDirectories: false)
    let usageFile = usageDir.appendingPathComponent("jev-purpose-v3.json")
    var usage = JevBook()
    usage.refresh(t)
    usage.attempts = 5_000
    usage.tokens = 1_000_000
    try JSONEncoder().encode(usage).write(to: usageFile)
    let provider = Fake()
    let account = provider.worker(usageDir)
    let verified = await account.connect("fixture-value")
    precondition(verified.enabled && verified.calls == 5_001 && verified.tokens == 1_000_077)
    try Data(sample.utf8).write(to: usageDir.appendingPathComponent("jev-inbox-v3"))
    let reviewed = await account.tick(now: t)
    precondition(reviewed.known == 1 && reviewed.calls == 5_002 && reviewed.tokens == 1_000_154)
    let resumed = provider.worker(usageDir)
    let persisted = await resumed.start()
    precondition(persisted.calls == reviewed.calls && persisted.tokens == reviewed.tokens)
    let tomorrow = await resumed.tick(now: t + 86400)
    precondition(tomorrow.calls == 0 && tomorrow.tokens == 0 && tomorrow.known == 1)
    precondition(provider.requests.count == 2)
    print("PASS verification and classification continue beyond 5,000 calls with daily usage preserved")

    let queueDir = dir.appendingPathComponent("backlog")
    try FileManager.default.createDirectory(at: queueDir, withIntermediateDirectories: false)
    let feed = queueDir.appendingPathComponent("jev-inbox-v3")
    let backlog = Fake()
    let learning = backlog.worker(queueDir)
    _ = await learning.connect("fixture-value")
    func writeFeed(_ tools: [String]) throws {
      let lines = tools.enumerated().map { index, tool in
        "\(String(format: "%016x", index + 10)) \(tool) unknown shell shell standalone leaf builder unknown"
      }
      try Data((lines.joined(separator: "\n") + "\n").utf8).write(to: feed, options: .atomic)
    }
    try writeFeed(["node", "swiftc", "tsc", "git"])
    status = await learning.tick(now: t)
    precondition(status.known == 1 && backlog.requests.last?.tool == "node")
    let fresh = ["bun", "bun", "bun", "rustc", "clang", "tsgo"]
    let freshRows = fresh.enumerated().map { index, tool in
      "\(String(format: "%016x", index + 50)) \(tool) unknown shell shell standalone leaf builder unknown"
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
      (.build, 0.85, "b"), (.worker, 0.99, "w"), (.browser, 1, "a"), (.session, 1, "i"),
      (.personal, 1, "p"), (.server, 1, "s"), (.system, 1, "o"), (.uncertain, 1, nil),
      (.build, 0.84, "b"), (.server, 0.7, "s")
    ]
    for (index, value) in scores.enumerated() {
      let entry = JevBook.Entry(kind: value.0, confidence: value.1, expires: t + 500)
      precondition(entry.role == value.2)
      cached.entries[String(format: "%016x", index + 1)] = entry
    }
    try FileManager.default.removeItem(at: file("jev-purpose-v3.json"))
    let old = """
    {"day":\(t / 86400),"attempts":3,"tokens":99,"entries":{"\(id)":{"kind":"memory","confidence":1,"expires":\(t + 500)}}}
    """
    try Data(old.utf8).write(to: file("jev-v1.json"))
    for name in ["enabled", "hints", "inbox", "apply-v3"] {
      try Data().write(to: file("jev-" + name))
    }
    let upgrade = backlog.worker(dir)
    let migrated = await upgrade.start()
    let empty = try String(contentsOf: file("jev-roles-v3"))
    precondition(!migrated.applying && migrated.known == 0 && empty.isEmpty)
    precondition(migrated.calls == 3 && migrated.tokens == 99 && backlog.requests.count == 9)
    for name in ["jev-v1.json", "jev-inbox", "jev-hints", "jev-apply-v3"] {
      precondition(!FileManager.default.fileExists(atPath: file(name).path))
    }
    print("PASS migration keeps billing, drops resource history, starts in observation mode")
    try JSONEncoder().encode(cached).write(to: file("jev-purpose-v3.json"))
    let optIn = await upgrade.setApplying(true)
    precondition(optIn.applying)
    let restarted = backlog.worker(dir)
    let summary = await restarted.start()
    let rolesAfter = try String(contentsOf: file("jev-roles-v3"))
    precondition(summary.applying && summary.development == 4 && summary.protected == 5 && summary.uncertain == 1 && summary.tentative == 2 && summary.known == 10)
    precondition(Set(rolesAfter.split(separator: "\n")) == Set(cached.roles.split(separator: "\n")))
    _ = await restarted.disconnect()
    precondition(!FileManager.default.fileExists(atPath: file("jev-apply-v3").path))
    print("PASS restart publishes strong roles and retains explicit permission until disconnect")

    let upgradeDir = dir.appendingPathComponent("revision")
    try FileManager.default.createDirectory(at: upgradeDir, withIntermediateDirectories: false)
    func saved(_ name: String) -> URL { upgradeDir.appendingPathComponent("jev-" + name) }
    let change = Fake()
    change.saved = "fixture-value"
    var previous = cached
    previous.revision = "previous-criteria"
    previous.attempts = 44
    previous.tokens = 990
    for name in ["enabled", "apply-v3", "roles-v3"] { try Data().write(to: saved(name)) }
    try JSONEncoder().encode(previous).write(to: saved("purpose-v2.json"))
    let initial = await change.worker(upgradeDir).start()
    precondition(!initial.applying && initial.known == 0 && initial.calls == 44 && initial.tokens == 990)
    precondition(!FileManager.default.fileExists(atPath: saved("purpose-v2.json").path))
    try JSONEncoder().encode(previous).write(to: saved("purpose-v3.json"))
    try Data("outdated".utf8).write(to: saved("roles-v3"))
    try Data().write(to: saved("apply-v3"))
    let revised = change.worker(upgradeDir)
    let afterChange = await revised.start()
    let cleared = try Data(contentsOf: saved("roles-v3"))
    precondition(!afterChange.applying && afterChange.known == 0 && cleared.isEmpty)
    precondition(afterChange.calls == 44 && afterChange.tokens == 990 && change.requests.isEmpty)
    let newReview = "0000000000000001 node dependency-script runtime indirect package leaf builder worker-pool"
    try Data("\(sample)\n\(newReview)\n".utf8).write(to: saved("inbox-v3"))
    let classified = await revised.tick(now: t)
    precondition(change.requests.first?.entry == "worker-pool" && classified.pending == 1 && classified.calls == 45)
    let bookAfter = try JSONDecoder().decode(JevBook.self, from: Data(contentsOf: saved("purpose-v3.json")))
    precondition(bookAfter.revision == JevAPI.revision && bookAfter.entries.count == 1)
    print("PASS stale v2 and revised prompts reset decisions, preserve billing and prioritize missed launches")

    var expiring = JevBook()
    expiring.refresh(t)
    for (kind, score, id) in [(JevKind.uncertain, 1.0, "a"), (.build, 0.69, "b"), (.worker, 0.9, "c")] {
      expiring.record(JevResult(kind: kind, confidence: score, tokens: 3), for: [id], live: [], now: t)
    }
    expiring.refresh(t + 6 * 3600)
    precondition(Set(expiring.entries.keys) == ["b", "c"] && expiring.entries["b"]?.role == nil)
    expiring.refresh(t + 86400)
    precondition(Set(expiring.entries.keys) == ["c"])
    print("PASS uncertain and tentative roles expire early while strong matches survive")

    let repeatDir = dir.appendingPathComponent("repeat")
    try FileManager.default.createDirectory(at: repeatDir, withIntermediateDirectories: false)
    let repeats = Fake()
    let firstPass = repeats.worker(repeatDir)
    _ = await firstPass.connect("fixture-value")
    repeats.kind = .uncertain
    func terminalFeed(_ key: String, _ entry: String = "script-runner") throws {
      let line = "\(key) node dependency-script agent agent-terminal standalone leaf other \(entry)"
      try Data(line.utf8).write(to: repeatDir.appendingPathComponent("jev-inbox-v3"), options: .atomic)
    }
    try terminalFeed("0000000000000111")
    let firstReview = await firstPass.tick(now: t)
    precondition(firstReview.calls == 2 && firstReview.uncertain == 1)
    precondition(repeats.requests.last?.launch == "agent-terminal")
    let nextSession = repeats.worker(repeatDir)
    _ = await nextSession.start()
    try terminalFeed("0000000000000222")
    let reuse = await nextSession.tick(now: t + 200)
    precondition(reuse.calls == firstReview.calls && reuse.tokens == firstReview.tokens && reuse.uncertain == 2)
    let emptyRoles = try String(contentsOf: repeatDir.appendingPathComponent("jev-roles-v3"))
    precondition(emptyRoles.isEmpty)
    repeats.kind = .worker
    try terminalFeed("0000000000000333", "test-runner")
    let distinct = await nextSession.tick(now: t + 201)
    precondition(distinct.calls == 3 && distinct.development == 1)
    try terminalFeed("0000000000000444", "test-runner")
    let confirmed = await nextSession.tick(now: t + 202)
    precondition(confirmed.calls == 4 && confirmed.development == 2)
    try terminalFeed("0000000000000222")
    let expired = await nextSession.tick(now: t + 6 * 3600)
    precondition(expired.calls == 5 && expired.uncertain == 0 && expired.development == 3)
    print("PASS identical uncertain labels share one call until original expiry while new roles stay independent")

    let full = dir.appendingPathComponent("full")
    try FileManager.default.createDirectory(at: full, withIntermediateDirectories: false)
    let fullFeed = full.appendingPathComponent("jev-inbox-v3")
    let fullBook = full.appendingPathComponent("jev-purpose-v3.json")
    let fullMock = Fake()
    fullMock.saved = "fixture-value"
    var filled = JevBook()
    filled.refresh(t)
    func hex(_ index: Int) -> String { String(format: "%016x", index) }
    for index in 1...JevBook.capacity {
      filled.entries[hex(index)] = JevBook.Entry(kind: .worker, confidence: 0.7, expires: t + 300 + index)
    }
    try JSONEncoder().encode(filled).write(to: fullBook)
    try Data().write(to: full.appendingPathComponent("jev-enabled"))
    let current = fullMock.worker(full)
    _ = await current.start()
    let live = "\(hex(1)) bun test shell shell standalone leaf builder unknown"
    let incoming = [5001, 5002].map { "\(hex($0)) swiftc compile shell shell standalone leaf builder unknown" }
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
    let decision = JevResult(kind: .worker, confidence: 0.75, tokens: 55)
    protected.record(decision, for: [hex(6001), hex(6002)], live: inUse, now: t)
    precondition(protected.entries.keys.count == JevBook.capacity && protected.tokens == 55)
    precondition(Set(protected.entries.keys) == inUse)
    print("PASS a batch larger than available space keeps current results ahead of departed patterns")

    try JSONEncoder().encode(filled).write(to: fullBook)
    let saturated = fullMock.worker(full)
    _ = await saturated.start()
    try Data("\(hex(6003)) git fetch shell shell standalone leaf builder unknown\n\(hex(6004)) bun test shell shell standalone leaf builder unknown".utf8).write(to: fullFeed)
    _ = await saturated.tick(now: t)
    let fullRows = (1...JevBook.capacity).filter { $0 != 1 }.map { "\(hex($0)) node run shell shell standalone leaf builder unknown" }
    try Data((fullRows + ["\(hex(6003)) git fetch shell shell standalone leaf builder unknown"]).joined(separator: "\n").utf8).write(to: fullFeed)
    status = await saturated.tick(now: t + 1)
    precondition(status.pending == 1 && status.calls == 1)
    try Data().write(to: fullFeed)
    status = await saturated.tick(now: t + 2)
    precondition(status.pending == 0 && status.calls == 2)
    print("PASS a fully active cache defers background calls until a slot is available")
  }
}

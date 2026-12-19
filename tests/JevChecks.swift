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
      return JevResult(kind: self.kind, confidence: state.executable == "other" ? 0.3 : 0.95, tokens: 77)
    }, readKey: { self.saved! }, saveKey: { self.saved = $0 }, deleteKey: { self.saved = nil })
  }
}

private actor ProviderGate {
  private var waiting: CheckedContinuation<Void, Never>?
  private var started: CheckedContinuation<Void, Never>?
  private(set) var calls: [String] = []

  func answer(_ state: JevState) async throws -> JevResult {
    calls.append(state.executable)
    if state.executable == "slow" {
      precondition(waiting == nil)
      await withCheckedContinuation { continuation in
        waiting = continuation
        started?.resume()
        started = nil
      }
    }
    if state.executable == "limit" { throw JevError.busy }
    return JevResult(kind: .build, confidence: 0.97, tokens: 17)
  }

  func waitForStart() async {
    if waiting == nil { await withCheckedContinuation { started = $0 } }
  }
  func release() {
    waiting?.resume()
    waiting = nil
  }
}

@main
struct JevChecks {
  static func testIsolation(_ root: URL) async throws {
    let dir = root.appendingPathComponent("backoff")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: false)
    try Data().write(to: dir.appendingPathComponent("jev-enabled-v4"))
    let client = JevLearning(directory: dir, lanes: JevLearning.maximumReviews, classify: { state, _ in
      if state.executable == "invalid" { throw JevError.format }
      if state.executable == "limit" { throw JevError.busy }
      return JevResult(kind: .other, confidence: 0.96, tokens: 12)
    }, readKey: { "fixture" })
    _ = await client.start()
    func feed(_ names: [String]) throws {
      let rows = names.enumerated().map { index, name in
        "\(String(format: "%016x", index + 1))\t\(name)\tparent\t00000\t1"
      }
      try Data(rows.joined(separator: "\n").utf8).write(to: dir.appendingPathComponent("jev-inbox-v4"), options: .atomic)
    }
    let now = Int(Date().timeIntervalSince1970)
    try feed(["cached", "invalid"])
    _ = await client.tick(now: now)
    let mixed = ["cached", "invalid", "other", "cached", "invalid"]
    try feed(mixed)
    let next = await client.tick(now: now + 1)
    precondition(next.known == 3 && next.calls == 3 && next.pending == 2)
    print("PASS invalid answer retries only its own input and duplicates, unrelated launches continue")
    try feed(mixed + ["limit"])
    _ = await client.tick(now: now + 2)
    try feed(mixed + ["limit", "waiting", "cached"])
    let limited = await client.tick(now: now + 3)
    precondition(limited.calls == 4 && limited.known == 4 && limited.pending == 4)
    precondition(limited.message == JevError.busy.rawValue)
    print("PASS cached answers continue during global rate limits without a provider request")
  }

  static func testReviewBurst(_ root: URL) async throws {
    let dir = root.appendingPathComponent("review-burst")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: false)
    try Data().write(to: dir.appendingPathComponent("jev-enabled-v4"))
    let client = JevLearning(directory: dir, lanes: JevLearning.maximumReviews, classify: { state, _ in
      if state.executable.hasPrefix("bad") { throw JevError.format }
      if state.executable == "limit" { throw JevError.busy }
      return JevResult(kind: state.executable == "cached" ? .other : .build, confidence: 0.97, tokens: 13)
    }, readKey: { "fixture" })
    _ = await client.start()
    let now = Int(Date().timeIntervalSince1970)
    var names = [String]()
    func add(_ more: [String]) throws {
      names += more
      let rows = names.enumerated().map { index, name in
        "\(String(format: "%016x", index + 1))\t\(name)\tparent\t00000\t1"
      }
      try Data(rows.joined(separator: "\n").utf8).write(to: dir.appendingPathComponent("jev-inbox-v4"), options: .atomic)
    }
    try add((1...6).map { "bad\($0)" })
    _ = await client.tick(now: now)
    try add(["fresh", "cached", "bad1"])
    let fast = await client.tick(now: now + 1)
    precondition(fast.calls == 8 && fast.development == 1 && fast.protected == 1 && fast.pending == 7)
    print("PASS six malformed answers cannot block fresh launches or duplicate retries")
    try add(["limit"])
    _ = await client.tick(now: now + 2)
    try add((1...80).map { "waiting\($0)" } + ["cached"])
    let held = await client.tick(now: now + 3)
    precondition(held.calls == 9 && held.protected == 2 && held.development == 1)
    precondition(held.message == JevError.busy.rawValue)
    print("PASS cache hits behind 80 misses complete during account backoff without using the network")

    let offlineDir = root.appendingPathComponent("offline")
    try FileManager.default.createDirectory(at: offlineDir, withIntermediateDirectories: false)
    try Data().write(to: offlineDir.appendingPathComponent("jev-enabled-v4"))
    let outage = JevLearning(directory: offlineDir, lanes: JevLearning.maximumReviews, classify: { state, _ in
      if state.executable.hasPrefix("offline") { throw JevError.unavailable }
      return JevResult(kind: .build, confidence: 0.97, tokens: 10)
    }, readKey: { "fixture" })
    _ = await outage.start()
    let rows = (1...6).map { "123456789012345\($0)\toffline\($0)\tparent\t00000\t1" }
    let outageFeed = offlineDir.appendingPathComponent("jev-inbox-v4")
    try Data(rows.joined(separator: "\n").utf8).write(to: outageFeed)
    let failed = await outage.tick(now: now + 65)
    precondition(failed.calls == 6 && failed.known == 0)
    try Data("1234567890123457\tfreshAfterOutage\tparent\t00000\t1".utf8).write(to: outageFeed)
    let stopped = await outage.tick(now: now + 66)
    precondition(stopped.calls == failed.calls)
    let recovered = await outage.tick(now: now + 67)
    precondition(recovered.calls > failed.calls && recovered.development == 1)
    print("PASS one shared network outage backs off once across all six lanes")
  }

  static func testParentReview(_ root: URL) async throws {
    let dir = root.appendingPathComponent("parents")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: false)
    func file(_ name: String) -> URL { dir.appendingPathComponent("jev-" + name) }
    for name in ["enabled-v4", "context-v1"] { try Data().write(to: file(name)) }
    let client = JevLearning(directory: dir, lanes: 6, classify: { state, _ in
      let known = state.executable == "service"
      return JevResult(kind: known ? .other : .uncertain, confidence: known ? 0.98 : 0.51, tokens: 11)
    }, reviewParent: { state, _ in
      precondition(state.context?.childExecutables == ["helper"])
      switch state.executable {
      case "driver": return JevResult(kind: .build, confidence: 0.98, tokens: 17)
      case "unresolved": return JevResult(kind: .uncertain, confidence: 0.42, tokens: 17)
      case "limited": throw JevError.busy
      default: preconditionFailure("only unresolved parents qualify")
      }
    }, readKey: { "fixture" })
    _ = await client.start()
    func row(_ id: Int, _ tool: String, _ child: String = "helper") -> String {
      "\(String(format: "%016x", id))\t\(tool)\truntime\t00110\t1\targv1\tscript.mjs\t\t010000\t\(child)\tparent"
    }
    let rows = [row(1, "driver"), row(2, "driver"), row(3, "service"), row(4, "leaf", ""), row(5, "unresolved")]
    try Data(rows.joined(separator: "\n").utf8).write(to: file("inbox-v4"))
    let result = await client.poll()
    precondition(result.calls == 6 && result.tokens == 78 && result.known == 5)
    precondition(result.development == 2 && result.protected == 1 && result.uncertain == 2)
    let hit = await client.poll()
    precondition(hit == result)
    let state = JevState.parse(Substring(rows[0]))!.1
    func body(_ refine: Bool) throws -> NSDictionary {
      let request = try JevAPI.request(state, key: "fixture", reviewParent: refine)
      return try JSONSerialization.jsonObject(with: request.httpBody!) as! NSDictionary
    }
    let first = try body(false), second = try body(true)
    precondition((first["state"] as! NSDictionary).isEqual(second["state"] as! NSDictionary))
    precondition(!(first["questions"] as! NSDictionary).isEqual(second["questions"] as! NSDictionary))
    print("PASS only unresolved parents get one follow-up, sharing the same evidence, lane and billed results")
    try Data(row(6, "limited").utf8).write(to: file("inbox-v4"))
    let failed = await client.poll()
    precondition(failed.calls == 8 && failed.tokens == 89 && failed.uncertain == 3)
    precondition(failed.message == JevError.busy.rawValue)
    let waiting = await client.poll()
    precondition(waiting.calls == 8 && waiting.pending == 0)
    print("PASS failed parent review retains the first uncertain answer, billing and provider backoff")
  }

  static func testLanes(_ root: URL) async throws {
    let dir = root.appendingPathComponent("lanes")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: false)
    try Data().write(to: dir.appendingPathComponent("jev-enabled-v4"))
    let gate = ProviderGate()
    let client = JevLearning(directory: dir, lanes: 4,
      classify: { state, _ in try await gate.answer(state) }, readKey: { "fixture" }, deleteKey: {})
    _ = await client.start()
    func feed(_ names: [String]) throws {
      let rows = names.enumerated().map { index, name in
        "\(String(format: "%016x", index + 1))\t\(name)\tshell\t00000\t1"
      }
      try Data(rows.joined(separator: "\n").utf8).write(to: dir.appendingPathComponent("jev-inbox-v4"), options: .atomic)
    }
    let now = Int(Date().timeIntervalSince1970)
    try feed(["slow"])
    let first = Task { await client.tick(now: now) }
    await gate.waitForStart()
    try feed(["slow", "slow", "second", "third", "fourth", "fifth"])
    let fast = await client.tick(now: now)
    precondition(fast.known == 3 && fast.pending == 3 && fast.calls == 4)
    let fifth = await client.tick(now: now)
    precondition(fifth.known == 4 && fifth.calls == 5)
    let live = try String(contentsOf: dir.appendingPathComponent("jev-roles-v4"))
    precondition(live.split(separator: "\n").count == 4)
    await gate.release()
    let complete = await first.value
    let calls = await gate.calls
    precondition(complete.known == 6 && complete.pending == 0 && complete.tokens == 85)
    precondition(calls.sorted() == ["fifth", "fourth", "second", "slow", "third"])
    print("PASS slow reply leaves three lanes free, publishes faster answers and joins a late duplicate")

    try feed(["slow", "slow", "second", "third", "fourth", "fifth", "limit", "ok", "a", "b", "wait"])
    let limited = await client.tick(now: now + 1)
    let backedOff = await client.tick(now: now + 58)
    precondition(limited.calls == 9 && backedOff.calls == 9 && backedOff.pending == 2)
    precondition(backedOff.message == JevError.busy.rawValue)
    print("PASS successful concurrent replies preserve provider backoff")

    try feed(["slow", "slow", "second", "third", "fourth", "fifth", "limit", "ok", "a", "b", "wait", "slow"])
    let late = Task { await client.tick(now: now + 65) }
    await gate.waitForStart()
    _ = await client.disconnect()
    await gate.release()
    let closed = await late.value
    precondition(!closed.enabled && !FileManager.default.fileExists(atPath: dir.appendingPathComponent("jev-roles-v4").path))
    print("PASS disconnect rejects a late reply from an earlier generation")
  }

  static func testPrivateFile(_ root: URL) async throws {
    let fs = FileManager.default
    let credentials = root.appendingPathComponent("credentials")
    let file = credentials.appendingPathComponent("typesafe.key")
    let secret = JevKey(directory: credentials)
    func mode(_ url: URL) throws -> Int { try fs.attributesOfItem(atPath: url.path)[.posixPermissions] as! Int }
    let data = root.appendingPathComponent("state")
    try fs.createDirectory(at: data, withIntermediateDirectories: false)
    func menu() -> JevLearning {
      JevLearning(directory: data, classify: { _, key in
        precondition(key == "synthetic-key")
        return JevResult(kind: .other, confidence: 0.95, tokens: 7)
      }, readKey: secret.read, saveKey: secret.save, deleteKey: secret.remove)
    }
    let enabled = data.appendingPathComponent("jev-enabled-v4")
    try Data().write(to: enabled)
    let missing = await menu().start()
    precondition(!missing.enabled && !fs.fileExists(atPath: enabled.path))
    let first = await menu().connect("synthetic-key")
    let permissions = try (mode(credentials), mode(file))
    precondition(first.enabled && permissions == (0o700, 0o600))
    let reopened = menu()
    let start = await reopened.start()
    precondition(start.enabled && start.calls == 1)
    let inbox = data.appendingPathComponent("jev-inbox-v4")
    for id in ["1111111111111111", "2222222222222222"] {
      try Data("\(id)\tuserapp\tparent\t01001\t0".utf8).write(to: inbox)
      let result = await reopened.tick()
      precondition(result.calls == 2 && result.protected >= 1)
    }
    let cached = await menu().start()
    precondition(cached.known == 2 && cached.protected == 2)
    let marker = data.appendingPathComponent("jev-context-v1")
    try fs.removeItem(at: marker)
    let row = "3333333333333333\tnode\tparent\t00100\t1\targv1\tvite-node check.ts\t\t000000\tesbuild\tbash"
    try Data(row.utf8).write(to: inbox)
    let basic = await reopened.tick()
    precondition(basic.calls == 2 && basic.pending == 0)
    try Data().write(to: marker)
    let detailed = await reopened.tick()
    precondition(detailed.calls == 3 && detailed.known == 3)
    let disconnect = await reopened.disconnect()
    precondition(!fs.fileExists(atPath: marker.path))
    print("PASS additional context requires separate permission and is revoked on disconnect")
    precondition(!disconnect.enabled && !fs.fileExists(atPath: file.path))
    print("PASS private file persists across restarts, shares protective answers and is removed on disconnect")
    try secret.save("first")
    try secret.save("replacement")
    let value = try secret.read()
    precondition(value == "replacement")
    try fs.setAttributes([.posixPermissions: 0o644], ofItemAtPath: file.path)
    precondition((try? secret.read()) == nil)
    try secret.remove()
    let target = root.appendingPathComponent("unrelated")
    try Data("sentinel".utf8).write(to: target)
    try fs.createSymbolicLink(at: file, withDestinationURL: target)
    precondition((try? secret.read()) == nil && (try? secret.save("secret")) == nil)
    try secret.remove()
    let sentinel = try String(contentsOf: target)
    precondition(sentinel == "sentinel")
    try fs.setAttributes([.posixPermissions: 0o755], ofItemAtPath: credentials.path)
    precondition((try? secret.save("secret")) == nil)
    print("PASS private credentials reject unsafe permissions and symlinks without touching the target")
  }

  static func testGroups(_ root: URL) async throws {
    func row(_ i: Int, _ mode: String = "-compile", flags: String = "01000") -> String {
      let id = String(format: "%016x", i)
      return "\(id)\ttool\tlauncher\t\(flags)\t1\targv1\t\(mode) demo\(i).abc one.abc two.abc -o demo\(i).xyz\t\t010000\t\tparent"
    }
    func state(_ i: Int, _ mode: String = "-compile", flags: String = "01000") -> JevState {
      JevState.parse(Substring(row(i, mode, flags: flags)))!.1
    }
    let states = [state(1), state(2)]
    let req = try JevAPI.groupRequest(states, key: "fixture")
    let doc = try JSONSerialization.jsonObject(with: req.httpBody!) as! [String: Any]
    let items = doc["state"] as! [String: Any]
    let queries = doc["questions"] as! [String: Any]
    precondition(Set(items.keys) == ["task0", "task1"] && Set(items.keys) == Set(queries.keys))
    for i in states.indices {
      let original = try JSONSerialization.jsonObject(with: JSONEncoder().encode(states[i])) as! NSDictionary
      precondition(original.isEqual(items["task\(i)"] as! NSDictionary))
    }
    for changed in [state(2, "--watch"), state(2, "-compile --serve"), state(2, flags: "01100"),
                    state(2, flags: "01010"), state(2, "script")] {
      precondition((try? JevAPI.groupRequest([states[0], changed], key: "fixture")) == nil)
    }
    precondition((try? JevAPI.groupRequest((1...7).map { state($0) }, key: "fixture")) == nil)
    let long = row(1).replacingOccurrences(of: "one.abc", with: String(repeating: "source.abc ", count: 260) + "one.abc")
    let large = JevState.parse(Substring(long))!.1
    precondition((try? JevAPI.groupRequest(Array(repeating: large, count: 6), key: "fixture")) == nil)
    let service = "0000000000000001\tcom.vendor.build\tcom.vendor.backend\t01010\t0\targv1\t--log-no-timestamp\t\t100000\t\tcom.vendor.backend"
    let background = JevState.parse(Substring(service))!.1
    precondition(background.groupKey == nil && background.appBundle && background.hasSocket)
    precondition(background.context?.runningOverMinute == true && background.context?.command == "com.vendor.build --log-no-timestamp")
    print("PASS grouped jobs retain complete evidence and separate modes, socket scopes, service data and request limits")

    let raw = """
    {"model":"jev-fixture","usage":{"input_tokens":131},"answers":{
      "task1":{"type":"choice","choice":"other","confidence":0.92,"probabilities":{"other":0.95,"browser":0,"build":0.05}},
      "task0":{"type":"choice","choice":"build","confidence":0.93,"probabilities":{"other":0.02,"browser":0,"build":0.98}}}}
    """
    let results = try JevAPI.decodeGroup(Data(raw.utf8), status: 200, count: 2)
    precondition(results.map(\.kind) == [.build, .other] && results.map(\.tokens) == [131, 0])
    for mismatch in [raw.replacingOccurrences(of: "task1", with: "task9"),
                     raw.replacingOccurrences(of: "0.95", with: "0.01")] {
      precondition((try? JevAPI.decodeGroup(Data(mismatch.utf8), status: 200, count: 2)) == nil)
    }
    precondition((try? JevAPI.decodeGroup(Data(raw.utf8), status: 200, count: 3)) == nil)
    print("PASS Jev reply keys bind each role regardless of order and reject missing, foreign and invalid decisions")

    func client(_ name: String, _ lines: [String], send: @escaping JevLearning.ClassifyGroup) async throws -> JevLearning {
      let dir = root.appendingPathComponent(name)
      try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: false)
      for marker in ["enabled-v4","context-v1"] { try Data().write(to: dir.appendingPathComponent("jev-" + marker)) }
      let learner = JevLearning(directory: dir, lanes: 6, classify: { _, _ in
        JevResult(kind: .other, confidence: 0.95, tokens: 41)
      }, classifyGroup: send, readKey: { "fixture" })
      _ = await learner.start()
      try Data(lines.joined(separator: "\n").utf8).write(to: dir.appendingPathComponent("jev-inbox-v4"))
      return learner
    }
    let now = Int(Date().timeIntervalSince1970)
    let grouped = try await client("grouped", [row(1),row(2)]) { group, _ in
      precondition(group == states)
      return results
    }
    let answer = await grouped.tick(now: now)
    let stored = try String(contentsOf: root.appendingPathComponent("grouped/jev-roles-v4"))
    precondition(answer.calls == 1 && answer.tokens == 131 && answer.pending == 0 && answer.known == 2)
    precondition(stored.contains("0000000000000001 b ") && stored.contains("0000000000000002 p "))
    let duplicate = await grouped.tick(now: now + 1)
    precondition(duplicate.calls == 1 && duplicate.tokens == 131)
    print("PASS separate local roles for distinct grouped commands, billed once and reused without another call")

    let fallback = try await client("missing", [row(1), row(2)]) { _, _ in [results[0]] }
    let rejected = await fallback.tick(now: now)
    precondition(rejected.known == 0 && rejected.pending == 2 && rejected.calls == 1)
    let recovered = await fallback.tick(now: now + 1)
    precondition(recovered.calls == 3 && recovered.tokens == 82 && recovered.protected == 2)
    let limited = try await client("limited", [row(1),row(2)]) { _, _ in throw JevError.busy }
    _ = await limited.tick(now: now)
    let blocked = await limited.tick(now: now + 5)
    precondition(blocked.calls == 1 && blocked.known == 0 && blocked.pending == 2)
    print("PASS partial grouped answers authorize nothing and retry individually while account rate limits remain in force")

    let many = try await client("many", (1...180).map {row($0)}) { group, _ in
      precondition(group.count == 6)
      return group.indices.map { i in JevResult(kind: .build, confidence: 0.98, tokens: i == 0 ? 120 : 0) }
    }
    for round in 1...5 {
      let status = await many.tick(now: now)
      precondition(status.calls == round * 6 && status.development == round * 36)
      precondition(status.pending == 180 - round * 36 && status.tokens == round * 720)
    }
    print("PASS 180 distinct tasks keep 180 decisions in 30 requests across five rounds of six lanes")
  }

  static func testServiceConfirmation(_ root: URL) async throws {
    let dir = root.appendingPathComponent("service-check")
    try FileManager.default.createDirectory(at: dir, withIntermediateDirectories: false)
    func file(_ name: String) -> URL { dir.appendingPathComponent("jev-" + name) }
    for flag in ["enabled-v4", "context-v1"] { try Data().write(to: file(flag)) }
    let primary: JevLearning.Classify = { state, _ in
      JevResult(kind: state.executable == "protected" ? .other : .build, confidence: 0.86, tokens: 10)
    }
    let confirmation: JevLearning.Classify = { state, _ in
      precondition(state.needsServiceCheck && state.executable != "protected")
      if state.executable == "offline" { throw JevError.unavailable }
      let kind: JevKind = state.executable == "worker" ? .build : .other
      return JevResult(kind: kind, confidence: 0.99, tokens: 20)
    }
    let worker = JevLearning(directory: dir, lanes: 6, classify: primary, verifyService: confirmation,
                             readKey: { "fixture" })
    _ = await worker.start()
    let rows = ["service","worker","protected","offline","direct"].enumerated().map { i, name in
      let flags = name == "direct" ? "00010" : "01010"
      return "112233445566778\(i)\t\(name)\tbackend\t\(flags)\t1\targv1\t--log-level\t\t100000\t\tbackend"
    }
    try Data(rows.joined(separator: "\n").utf8).write(to: file("inbox-v4"))
    let result = await worker.poll()
    precondition(result.calls == 8 && result.tokens == 90 && result.uncertain == 1)
    let roles = try String(contentsOf: file("roles-v4"))
    for (i, role) in ["p 990","b 860","p 860","u 0","b 860"].enumerated() {
      precondition(roles.contains("112233445566778\(i) \(role) "))
    }
    let sample = JevState.parse(Substring(rows[0]))!.1
    func request(_ verify: Bool) throws -> [String: Any] {
      let payload = try JevAPI.request(sample, key: "fixture", verifyService: verify)
      return try JSONSerialization.jsonObject(with: payload.httpBody!) as! [String: Any]
    }
    let original = try request(false), service = try request(true)
    precondition((original["state"] as! NSDictionary).isEqual(service["state"] as! NSDictionary))
    precondition(!(original["questions"] as! NSDictionary).isEqual(service["questions"] as! NSDictionary))
    print("PASS bundled socket workers need Jev agreement, failures stay unresolved and protected processes skip extra calls")
  }

  static func main() async throws {
    let id = "123456789abcdef0"
    let sample = "\(id)\tbun\tSome New Launcher\t00100\t0"
    let (_, state, _) = JevState.parse(Substring(sample))!
    precondition(state.executable == "bun" && state.parent == "Some New Launcher" && state.hasChildren)
    for line in ["\(id)\t/private/exec\tparent\t00000\t1", "\(id)\texec\t/secret\t00000\t1",
                 "\(id)\texec\tparent\t00003\t1", "\(id)\texec\tparent\t00000\t1\targ",
                 "\(id)\texec\tparent\ninjection\t00000\t0", "0000000000000000\texec\tp\t00000\t0"] {
      precondition(JevState.parse(Substring(line)) == nil)
    }
    let unsafe = JevState(executable: "/private/path", parent: "other", hasTerminal: true,
                          appBundle: false, hasChildren: false, hasSocket: false, sessionLeader: false)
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
    precondition(Set(publicState.keys) == ["executable", "parent", "hasTerminal", "appBundle", "hasChildren", "hasSocket", "sessionLeader"])
    let questions = json["questions"] as! [String: [String: Any]]
    precondition(questions["purpose"]?["type"] as? String == "choice")
    precondition((try? JevAPI.request(state, key: "bad\nkey")) == nil)
    print("PASS basic Jev requests contain names and five booleans, bearer stays in header")

    let generic = "\(id)\tExample Viewer\tnode\t01111\t1\targv1\t--novel-switch check.abc -x\t\t001000\thelper|worker\tancestor"
    let state1 = JevState.parse(Substring(generic))!.1
    precondition(state1.context?.command == "Example Viewer --novel-switch check.abc -x")
    precondition(state1.context?.childExecutables == ["helper", "worker"])
    precondition(state1.context?.largeFootprint == true)
    let service = "\(id)\tshared-name\tlaunchd\t00000\t0\targv1\t\t\t100110\t\t"
    let app = "\(id)\tChrome\tnode\t01001\t1\targv1\t--headless --remote-debugging-pipe\t\t000000\t\t"
    let module = "\(id)\tnode\tnode\t10110\t1\targv1\tworker.js\trunner\t010000\tbrowser\tdevqd"
    let terminal = "\(id)\tuntested\tbash\t10110\t1\targv1\tbuild unknown.new --run\t\t010000\tchild\tzsh"
    precondition(JevState.parse(Substring(service))?.1.context?.runningOverMinute == true)
    precondition(JevState.parse(Substring(module))?.1.context?.packageName == "runner")
    precondition(JevState.parse(Substring(terminal))?.1.context?.cpuBusy == true)
    // A long-running script with an attached compiler needs the same
    // context as a development server. Only the invocation distinguishes them.
    let script = "\(id)\tnode\tnode\t10110\t1\targv1\tvite-node --config demo.mjs verify.ts\t\t111000\tesbuild\tdevqd"
    let watch = script.replacingOccurrences(of: "verify.ts", with: "--watch verify.ts")
    let server = script.replacingOccurrences(of: "vite-node --config demo.mjs verify.ts", with: "vite --host")
    let runnerStates = [script, watch, server].compactMap { JevState.parse(Substring($0))?.1 }
    precondition(Set(runnerStates.map(\.fingerprint)).count == 3)
    precondition(runnerStates.allSatisfy { $0.hasTerminal && $0.hasSocket && $0.hasChildren &&
      $0.context?.childExecutables == ["esbuild"] && $0.context?.runningOverMinute == true &&
      $0.context?.largeFootprint == true && $0.context?.cpuBusy == true })
    precondition(runnerStates[0].context?.command == "node vite-node --config demo.mjs verify.ts")
    precondition(runnerStates[1].context?.command.contains("--watch") == true)
    precondition(runnerStates[2].context?.command == "node vite --host")
    print("PASS busy script runner, watch mode and server retain distinct evidence with the same helper")
    let driver = "\(id)\tnode\tnode\t00110\t1\targv1\tcapture.mjs batch\t\t010000\tGoogle Chrome\tbun"
    let listener = driver.replacingOccurrences(of: "batch", with: "--stdio")
    let browser = "\(id)\tGoogle Chrome\tnode\t01111\t1\targv1\t--headless --remote-debugging-pipe\t\t010000\tGoogle Chrome Helper\tnode"
    let tasks = [driver, listener, browser].map { JevState.parse(Substring($0))!.1 }
    precondition(Set(tasks.map(\.fingerprint)).count == 3)
    precondition(tasks[0].context?.childExecutables == [tasks[2].executable])
    precondition(tasks[1].context?.command.contains("--stdio") == true)
    print("PASS browser driver, persistent service and engine provide distinct evidence to one Jev question")
    let renderer = "\(id)\tExample Helper (Renderer)\tExample\t01000\t1\targv1\t--type --lang --no-sandbox\t\t110000\t\tlaunchd"
    let helperState = JevState.parse(Substring(renderer))!.1
    precondition(helperState.appBundle && !helperState.hasChildren)
    precondition(helperState.context?.command.contains("--type") == true)
    for refine in [false, true] {
      var prompt: NSDictionary?
      for input in [driver, browser, renderer] {
        let state = JevState.parse(Substring(input))!.1
        let request = try JevAPI.request(state, key: "fixture", reviewParent: refine)
        let payload = try JSONSerialization.jsonObject(with: request.httpBody!) as! [String: Any]
        let encoded = payload["state"] as! [String: Any]
        let facts = encoded["context"] as! [String: Any]
        precondition(facts["childExecutables"] as? [String] == state.context?.childExecutables)
        precondition(facts["command"] as? String == state.context?.command)
        let current = payload["questions"] as! NSDictionary
        if let prompt { precondition(prompt.isEqual(current)) }
        prompt = current
      }
    }
    print("PASS automation scripts, browser engines and renderer helpers keep their own evidence on both Jev passes")
    for row in [generic, service, app, module, terminal, script, watch, server, driver, listener, browser, renderer] {
      let rich = JevState.parse(Substring(row))!.1
      let request = try JevAPI.request(rich, key: "fixture-value")
      let payload = try JSONSerialization.jsonObject(with: request.httpBody!) as! [String: Any]
      let context = (payload["state"] as! [String: Any])["context"] as! [String: Any]
      precondition(context["command"] as? String == rich.context?.command)
      precondition((payload["questions"] as! NSDictionary).isEqual(questions as NSDictionary))
      precondition(!String(decoding: request.httpBody!, as: UTF8.self).contains(id))
    }
    print("PASS one question for all commands, services, bundles, terminals and packages")
    for (a, b) in [("check.abc", "next.xyz"), ("001000", "101000"), ("helper", "other"), ("-x", "--new")] {
      let variant = JevState.parse(Substring(generic.replacingOccurrences(of: a, with: b)))!.1
      precondition(variant.fingerprint != state1.fingerprint)
    }
    for invalid in ["--flag=value", "--run /path", "a\tb", "a:b", "run\nnow", "a  b", String(repeating: "a", count: 128)] {
      precondition(JevState.parse(Substring(generic.replacingOccurrences(of: "check.abc", with: invalid))) == nil)
    }
    for bad in ["argv2", "argv", ""] {
      precondition(JevState.parse(Substring(generic.replacingOccurrences(of: "argv1", with: bad))) == nil)
    }
    precondition(JevState.parse(Substring(generic.replacingOccurrences(of: "helper", with: "/private/helper"))) == nil)
    precondition(JevState.parse(Substring(module.replacingOccurrences(of: "runner", with: "path/runner"))) == nil)
    precondition(JevState.parse(Substring(service.replacingOccurrences(of: "100110", with: "10011x"))) == nil)
    print("PASS changed evidence invalidates fingerprints and malformed argument records fail closed")

    let raw = """
      {"model":"jev-1.16.0","usage":{"input_tokens":190,"output_tokens":8},
       "answers":{"purpose":{"type":"choice","choice":"build","confidence":0.94,
       "probabilities":{"other":0.05,"browser":0,"build":0.95}}}}
      """
    let answer = try JevAPI.decode(Data(raw.utf8), status: 200)
    precondition(answer.kind == .build && answer.confidence == 0.94 && answer.tokens == 190)
    let labels = questions["purpose"]?["criteria"] as! [String: String]
    precondition(Set(labels.keys) == ["build", "browser", "other"])
    let low = try JevAPI.decode(Data(raw.replacingOccurrences(of: "0.94", with: "0.25").utf8), status: 200)
    precondition(low.kind == .uncertain && low.confidence == 0.25)
    let oldReply = raw.replacingOccurrences(of: "\"other\":0.05", with: "\"other\":0.05,\"worker\":0.0")
    precondition((try? JevAPI.decode(Data(oldReply.utf8), status: 200)) == nil)
    print("PASS compact Jev roles preserve uncertainty and reject old answer schemas")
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
    try await testPrivateFile(dir)
    try await testLanes(dir)
    try await testServiceConfirmation(dir)
    try await testGroups(dir)
    try await testIsolation(dir)
    try await testReviewBurst(dir)
    try await testParentReview(dir)
    let mock = Fake()
    let worker = mock.worker(dir)
    let t = Int(Date().timeIntervalSince1970)
    try Data("\(id) 200 300 2 60 \(t)\n".utf8).write(to: file("patterns"))
    try Data().write(to: file("jev-enabled"))
    try Data(sample.utf8).write(to: file("jev-inbox-v4"))
    let legacy = await worker.start()
    precondition(!legacy.enabled)
    try FileManager.default.removeItem(at: file("jev-enabled"))
    _ = await worker.start()
    _ = await worker.tick()
    precondition(mock.requests.isEmpty)
    mock.failure = .key
    var status = await worker.connect("fixture-value")
    precondition(!status.enabled && mock.saved == nil && !FileManager.default.fileExists(atPath: file("jev-enabled-v4").path))
    mock.failure = nil
    status = await worker.connect("fixture-value")
    precondition(status.enabled && mock.saved != nil && status.known == 0)
    try Data("\(sample)\n\(sample)\n2222222222222222\tother\tshell\t00000\t0\n".utf8)
      .write(to: file("jev-inbox-v4"))
    status = await worker.tick(now: t)
    precondition(mock.requests.last == state && status.known == 1 && status.pending == 1)
    status = await worker.tick(now: t + 1)
    precondition(status.known == 2 && status.development == 2 && status.tentative == 1 && status.uncertain == 0 && status.pending == 0)
    let roles = try String(contentsOf: file("jev-roles-v4"))
    precondition(roles.contains("\(id) b 950 \(t + 30 * 86400)\n") && roles.contains("2222222222222222 u 300 "))
    let cache = try String(contentsOf: file("jev-purpose-v4.json"))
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
    for name in ["enabled-v4", "inbox-v4", "roles-v4", "apply-v4"] {
      precondition(!FileManager.default.fileExists(atPath: file("jev-" + name).path))
    }
    print("PASS restart deduplication, cache expiry, 429 backoff, recovery and disconnect")
    // Exercise both paid paths from a persisted count at the former cutoff.
    let usageDir = dir.appendingPathComponent("usage")
    try FileManager.default.createDirectory(at: usageDir, withIntermediateDirectories: false)
    let usageFile = usageDir.appendingPathComponent("jev-purpose-v4.json")
    var usage = JevBook()
    usage.refresh(t)
    usage.attempts = 5_000
    usage.tokens = 1_000_000
    try JSONEncoder().encode(usage).write(to: usageFile)
    let provider = Fake()
    let account = provider.worker(usageDir)
    let verified = await account.connect("fixture-value")
    precondition(verified.enabled && verified.calls == 5_001 && verified.tokens == 1_000_077)
    try Data(sample.utf8).write(to: usageDir.appendingPathComponent("jev-inbox-v4"))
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
    let feed = queueDir.appendingPathComponent("jev-inbox-v4")
    let backlog = Fake()
    let learning = backlog.worker(queueDir)
    _ = await learning.connect("fixture-value")
    func writeFeed(_ tools: [String]) throws {
      let lines = tools.enumerated().map { index, tool in
        "\(String(format: "%016x", index + 10))\t\(tool)\tshell\t00000\t0"
      }
      try Data((lines.joined(separator: "\n") + "\n").utf8).write(to: feed, options: .atomic)
    }
    try writeFeed(["node", "swiftc", "tsc", "git"])
    status = await learning.tick(now: t)
    precondition(status.known == 1 && backlog.requests.last?.executable == "node")
    let fresh = ["bun", "bun", "bun", "rustc", "clang", "tsgo"]
    let freshRows = fresh.enumerated().map { index, tool in
      "\(String(format: "%016x", index + 50))\t\(tool)\tshell\t00000\t0"
    }
    try Data(freshRows.joined(separator: "\n").utf8).write(to: feed, options: .atomic)
    status = await learning.tick(now: t + 1)
    precondition(backlog.requests.last?.executable == "bun", "live work waited behind departed workers")
    precondition(status.known == 4 && status.pending == 6 && status.tokens == 3 * 77)
    precondition(status.calls == 3 && backlog.requests.count == 3)
    print("PASS one paid request covers three identical live inputs with separate cache entries")
    for i in 2...4 { status = await learning.tick(now: t + i) }
    precondition(backlog.requests.suffix(3).map(\.executable) == ["rustc", "swiftc", "clang"])
    for i in 5...7 { status = await learning.tick(now: t + i) }
    precondition(status.pending == 0 && status.known == 10 && status.calls == 9)
    precondition(backlog.requests.suffix(3).map(\.executable) == ["tsgo", "tsc", "git"])
    let restored = backlog.worker(queueDir)
    _ = await restored.start()
    status = await restored.tick(now: t + 8)
    precondition(status.known == 10 && status.calls == 9 && backlog.requests.count == 9)
    print("PASS new live requests make progress, periodic FIFO drains old work and grouped entries survive restart")

    let burstDir = dir.appendingPathComponent("burst")
    try FileManager.default.createDirectory(at: burstDir, withIntermediateDirectories: false)
    let serial = Fake()
    let burst = serial.worker(burstDir)
    _ = await burst.connect("fixture-value")
    let work = (1...6).map { "\(String(format: "%016x", $0))\tworker\($0)\tparent\t00000\t\($0 == 6 ? 1 : 0)" }
    try Data(work.joined(separator: "\n").utf8).write(to: burstDir.appendingPathComponent("jev-inbox-v4"))
    let batch = await burst.poll()
    precondition(batch.known == 3 && batch.pending == 3 && batch.calls == 4)
    precondition(serial.requests.dropFirst().map(\.executable) == ["worker6", "worker1", "worker2"])
    serial.failure = .busy
    let blocked = await burst.poll()
    let backingOff = await burst.poll()
    precondition(blocked.calls == 5 && backingOff.calls == 5 && backingOff.pending == 3)
    precondition(serial.requests.count == 5 && serial.requests.last?.executable == "worker3")
    _ = await burst.disconnect()
    let stopped = await burst.poll()
    precondition(!stopped.enabled && serial.requests.count == 5)
    print("PASS one poll handles a fresh launch and backlog serially, stopping at backoff or disconnect")

    var cached = JevBook()
    cached.refresh(t)
    let scores: [(JevKind, Double, String?)] = [
      (.build, 0.85, "b"), (.build, 0.99, "b"), (.browser, 1, "a"), (.other, 1, "p"),
      (.other, 0.99, "p"), (.other, 0.90, "p"), (.other, 0.85, "p"), (.uncertain, 1, nil),
      (.build, 0.84, "b"), (.other, 0.7, "p")
    ]
    for (index, value) in scores.enumerated() {
      let entry = JevBook.Entry(kind: value.0, confidence: value.1, expires: t + 500)
      precondition(entry.role == value.2)
      cached.entries[String(format: "%016x", index + 1)] = entry
    }
    try FileManager.default.removeItem(at: file("jev-purpose-v4.json"))
    let old = """
    {"day":\(t / 86400),"attempts":3,"tokens":99,"entries":{"\(id)":{"kind":"memory","confidence":1,"expires":\(t + 500)}}}
    """
    try Data(old.utf8).write(to: file("jev-v1.json"))
    for name in ["enabled-v4", "hints", "inbox", "apply-v4"] {
      try Data().write(to: file("jev-" + name))
    }
    let upgrade = backlog.worker(dir)
    let migrated = await upgrade.start()
    let empty = try String(contentsOf: file("jev-roles-v4"))
    precondition(!migrated.applying && migrated.known == 0 && empty.isEmpty)
    precondition(migrated.calls == 3 && migrated.tokens == 99 && backlog.requests.count == 9)
    for name in ["jev-v1.json", "jev-inbox", "jev-hints", "jev-apply-v4"] {
      precondition(!FileManager.default.fileExists(atPath: file(name).path))
    }
    print("PASS migration keeps billing, drops resource history, starts in observation mode")
    try JSONEncoder().encode(cached).write(to: file("jev-purpose-v4.json"))
    let optIn = await upgrade.setApplying(true)
    precondition(optIn.applying)
    let restarted = backlog.worker(dir)
    let summary = await restarted.start()
    let rolesAfter = try String(contentsOf: file("jev-roles-v4"))
    precondition(summary.applying && summary.development == 4 && summary.protected == 5 && summary.uncertain == 1 && summary.tentative == 2 && summary.known == 10)
    precondition(Set(rolesAfter.split(separator: "\n")) == Set(cached.roles.split(separator: "\n")))
    _ = await restarted.disconnect()
    precondition(!FileManager.default.fileExists(atPath: file("jev-apply-v4").path))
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
    for name in ["enabled-v4", "apply-v4", "roles-v4"] { try Data().write(to: saved(name)) }
    try JSONEncoder().encode(previous).write(to: saved("purpose-v3.json"))
    let initial = await change.worker(upgradeDir).start()
    precondition(!initial.applying && initial.known == 0 && initial.calls == 44 && initial.tokens == 990)
    precondition(!FileManager.default.fileExists(atPath: saved("purpose-v3.json").path))
    try JSONEncoder().encode(previous).write(to: saved("purpose-v4.json"))
    try Data("outdated".utf8).write(to: saved("roles-v4"))
    try Data().write(to: saved("apply-v4"))
    let revised = change.worker(upgradeDir)
    let afterChange = await revised.start()
    let cleared = try Data(contentsOf: saved("roles-v4"))
    precondition(!afterChange.applying && afterChange.known == 0 && cleared.isEmpty)
    precondition(afterChange.calls == 44 && afterChange.tokens == 990 && change.requests.isEmpty)
    let newReview = "0000000000000001\tcustom.tool\truntime\t00000\t1"
    try Data("\(sample)\n\(newReview)\n".utf8).write(to: saved("inbox-v4"))
    let classified = await revised.tick(now: t)
    precondition(change.requests.first?.executable == "custom.tool" && classified.pending == 1 && classified.calls == 45)
    let bookAfter = try JSONDecoder().decode(JevBook.self, from: Data(contentsOf: saved("purpose-v4.json")))
    precondition(bookAfter.revision == JevAPI.revision && bookAfter.entries.count == 1)
    print("PASS stale v3 and revised prompts reset decisions, preserve billing and prioritize missed launches")

    var expiring = JevBook()
    expiring.refresh(t)
    for (kind, score, id) in [(JevKind.uncertain, 1.0, "a"), (.build, 0.69, "b"), (.build, 0.9, "c")] {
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
      let line = "\(key)\tnode\t\(entry)\t10000\t0"
      try Data(line.utf8).write(to: repeatDir.appendingPathComponent("jev-inbox-v4"), options: .atomic)
    }
    try terminalFeed("0000000000000111")
    let firstReview = await firstPass.tick(now: t)
    precondition(firstReview.calls == 2 && firstReview.uncertain == 1)
    precondition(repeats.requests.last?.hasTerminal == true)
    let nextSession = repeats.worker(repeatDir)
    _ = await nextSession.start()
    try terminalFeed("0000000000000222")
    let reuse = await nextSession.tick(now: t + 200)
    precondition(reuse.calls == firstReview.calls && reuse.tokens == firstReview.tokens && reuse.uncertain == 2)
    let emptyRoles = try String(contentsOf: repeatDir.appendingPathComponent("jev-roles-v4"))
    precondition(emptyRoles.split(separator: "\n").count == 2 && emptyRoles.contains(" u "))
    repeats.kind = .build
    try terminalFeed("0000000000000333", "test-runner")
    let distinct = await nextSession.tick(now: t + 201)
    precondition(distinct.calls == 3 && distinct.development == 1)
    try terminalFeed("0000000000000444", "test-runner")
    let confirmed = await nextSession.tick(now: t + 202)
    precondition(confirmed.calls == 4 && confirmed.development == 2)
    try terminalFeed("0000000000000222")
    let expired = await nextSession.tick(now: t + 6 * 3600)
    precondition(expired.calls == (t / 86400 == (t + 6 * 3600) / 86400 ? 5 : 1) && expired.uncertain == 0 && expired.development == 3)
    print("PASS identical uncertain labels share one call until original expiry while new roles stay independent")

    let full = dir.appendingPathComponent("full")
    try FileManager.default.createDirectory(at: full, withIntermediateDirectories: false)
    let fullFeed = full.appendingPathComponent("jev-inbox-v4")
    let fullBook = full.appendingPathComponent("jev-purpose-v4.json")
    let fullMock = Fake()
    fullMock.saved = "fixture-value"
    var filled = JevBook()
    filled.refresh(t)
    func hex(_ index: Int) -> String { String(format: "%016x", index) }
    for index in 1...JevBook.capacity {
      filled.entries[hex(index)] = JevBook.Entry(kind: .build, confidence: 0.7, expires: t + 300 + index)
    }
    try JSONEncoder().encode(filled).write(to: fullBook)
    try Data().write(to: full.appendingPathComponent("jev-enabled-v4"))
    let current = fullMock.worker(full)
    _ = await current.start()
    let live = "\(hex(1))\tbun\tshell\t00000\t0"
    let incoming = [5001, 5002].map { "\(hex($0))\tswiftc\tshell\t00000\t0" }
    try Data(([live] + incoming).joined(separator: "\n").utf8).write(to: fullFeed)
    _ = await current.tick(now: t)
    status = await current.tick(now: t + 1)
    precondition(fullMock.requests.count == 1, "an active cached pattern was evicted and requested again")
    let retained = try JSONDecoder().decode(JevBook.self, from: Data(contentsOf: fullBook))
    precondition(status.known == JevBook.capacity && status.tokens == 77)
    precondition(retained.entries[hex(1)]?.expires == t + 301)
    precondition(retained.entries[hex(2)] == nil && retained.entries[hex(3)] == nil)
    precondition(retained.entries[hex(5001)] != nil && retained.entries[hex(5002)] != nil)
    try Data("\(hex(2))\tcompiler\tshell\t00000\t0".utf8).write(to: fullFeed)
    _ = await current.tick(now: t + 2)
    let returned = try JSONDecoder().decode(JevBook.self, from: Data(contentsOf: fullBook))
    precondition(fullMock.requests.count == 1 && returned.entries[hex(2)]?.expires == t + 302)
    precondition(returned.displaced.isEmpty)
    print("PASS exact displaced role restored without a new call, persistence of overflow or expiry extension")
    try Data(([live] + incoming).joined(separator: "\n").utf8).write(to: fullFeed)
    let relaunched = fullMock.worker(full)
    _ = await relaunched.start()
    _ = await relaunched.tick(now: t + 2)
    precondition(fullMock.requests.count == 1)
    _ = await relaunched.tick(now: t + 302)
    precondition(fullMock.requests.count == 2 && fullMock.requests.last?.executable == "bun")
    print("PASS full cache keeps live patterns through grouped inserts and restart without extending expiry")

    // A full book used to evict a recently used short-lived answer on the
    // very next miss. Reproduce a gap in the feed, insertion and relaunch.
    var mixed = JevBook()
    mixed.refresh(t)
    for index in 1...JevBook.capacity {
      mixed.entries[hex(index)] = JevBook.Entry(kind: .other, confidence: 0.98,
                                               expires: t + 29 * 86400 + index)
    }
    mixed.entries[hex(1)] = JevBook.Entry(kind: .uncertain, confidence: 0.42, expires: t + 300)
    mixed.entries[hex(2)] = JevBook.Entry(kind: .build, confidence: 0.8, expires: t + 400)
    try JSONEncoder().encode(mixed).write(to: fullBook)
    let cacheMock = Fake()
    cacheMock.saved = "fixture-value"
    let warm = cacheMock.worker(full)
    _ = await warm.start()
    let recentlyUsed = "\(hex(1))\tunknown\tshell\t00000\t0\n\(hex(2))\tcompiler\tshell\t00000\t0"
    try Data(recentlyUsed.utf8).write(to: fullFeed)
    _ = await warm.tick(now: t)
    precondition(cacheMock.requests.isEmpty)
    try Data(incoming.joined(separator: "\n").utf8).write(to: fullFeed)
    _ = await warm.tick(now: t + 15)
    precondition(cacheMock.requests.count == 1)
    let again = cacheMock.worker(full)
    _ = await again.start()
    try Data(recentlyUsed.utf8).write(to: fullFeed)
    _ = await again.tick(now: t + 20)
    _ = await again.tick(now: t + 21)
    precondition(cacheMock.requests.count == 1, "evicted recent answers before their original expiry")
    let saved = try JSONDecoder().decode(JevBook.self, from: Data(contentsOf: fullBook))
    precondition(saved.entries.count == JevBook.capacity && saved.entries[hex(3)] == nil)
    precondition(saved.entries[hex(1)]?.expires == t + 300 && saved.entries[hex(2)]?.expires == t + 400)
    _ = await again.tick(now: t + 301)
    precondition(cacheMock.requests.count == 2 && cacheMock.requests.last?.executable == "unknown")
    print("PASS recently reused short-lived decisions survive eviction and restart until original expiry")

    var protected = filled
    var inUse = Set(protected.entries.keys)
    inUse.remove(hex(2))
    inUse.insert(hex(6002))
    let decision = JevResult(kind: .build, confidence: 0.75, tokens: 55)
    protected.record(decision, for: [hex(6001), hex(6002)], live: inUse, now: t)
    precondition(protected.entries.keys.count == JevBook.capacity && protected.tokens == 55)
    precondition(Set(protected.entries.keys) == inUse)
    print("PASS a batch larger than available space keeps current results ahead of departed patterns")

    try JSONEncoder().encode(filled).write(to: fullBook)
    let saturated = fullMock.worker(full)
    _ = await saturated.start()
    try Data("\(hex(6003))\tgit\tshell\t00000\t0\n\(hex(6004))\tbun\tshell\t00000\t0".utf8).write(to: fullFeed)
    _ = await saturated.tick(now: t)
    let fullRows = (1...JevBook.capacity).filter { $0 != 1 }.map { "\(hex($0))\tnode\tshell\t00000\t0" }
    try Data((fullRows + ["\(hex(6003))\tgit\tshell\t00000\t0"]).joined(separator: "\n").utf8).write(to: fullFeed)
    status = await saturated.tick(now: t + 1)
    precondition(status.pending == 1 && status.calls == 1)
    try Data().write(to: fullFeed)
    status = await saturated.tick(now: t + 2)
    precondition(status.pending == 0 && status.calls == 2)
    print("PASS a fully active cache defers background calls until a slot is available")
  }
}

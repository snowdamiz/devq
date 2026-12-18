import Foundation

struct JevBook: Codable {
  struct Entry: Codable {
    let kind: JevKind
    let confidence: Double
    let expires: Int
    var passiveInput: String?
    // Optional for earlier books. Reading an answer never renews its expiry.
    var lastUsed: Int?
    var role: String? {
      guard (0.70...1).contains(confidence) else { return nil }
      switch kind {
      case .build: return "b"
      case .browser: return "a"
      case .other: return "p"
      case .uncertain: return nil
      }
    }
  }
  var revision: String? = JevAPI.revision
  var entries = [String: Entry]()
  var day = 0, attempts = 0, tokens = 0
  static let capacity = 4096

  mutating func refresh(_ now: Int) {
    if day < now / 86400 {
      day = now / 86400
      attempts = 0
      tokens = 0
    }
    entries = entries.filter { $0.value.expires > now }
  }

  mutating func record(_ result: JevResult, for ids: [String], live: Set<String>, now: Int,
                       fingerprint: String? = nil) {
    let lifetime = result.kind == .uncertain ? 6 * 3600 : result.confidence < 0.85 ? 86400 : 30 * 86400
    let entry = Entry(kind: result.kind, confidence: result.confidence, expires: now + lifetime,
                      passiveInput: result.kind == .uncertain || result.kind == .other ? fingerprint : nil)
    store(entry, for: ids, live: live, now: now)
    tokens += result.tokens
  }

  mutating func store(_ answer: Entry, for ids: [String], live: Set<String>, now: Int) {
    var entry = answer
    entry.lastUsed = now
    let overflow = entries.count + ids.count - Self.capacity
    var incoming = ids
    if overflow > 0 {
      // A live hit must survive the next poll. Never extend expiry to keep it.
      let idle = entries.filter { !live.contains($0.key) }
      if overflow > idle.count {
        // A batch can contain both departed and current patterns. If the
        // live set fills the book, keep the current results first.
        incoming = ids.filter(live.contains) + ids.filter { !live.contains($0) }
      }
      // Evict by last use. Expiry alone disproportionately evicts tentative
      // answers between launches, even when older unused answers remain.
      func older(_ a: Dictionary<String, Entry>.Element, _ b: Dictionary<String, Entry>.Element) -> Bool {
        let x = a.value.lastUsed ?? 0, y = b.value.lastUsed ?? 0
        return x == y ? a.value.expires < b.value.expires : x < y
      }
      if overflow == 1 {
        if let oldest = idle.min(by: older) { entries.removeValue(forKey: oldest.key) }
      } else {
        for old in idle.sorted(by: older).prefix(overflow) { entries.removeValue(forKey: old.key) }
      }
    }
    for id in incoming.prefix(max(0, Self.capacity - entries.count)) { entries[id] = entry }
  }

  var roles: String {
    entries.compactMap { id, e in
      guard id.count == 16, id.allSatisfy(\.isHexDigit) else { return nil }
      let kind = e.role ?? "u"
      return "\(id) \(kind) \(Int(e.confidence * 1000)) \(e.expires)\n"
    }.joined()
  }
}

struct JevStatus {
  var enabled = false
  var known = 0, pending = 0, development = 0, protected = 0, calls = 0, tokens = 0
  var uncertain = 0, tentative = 0
  var applying = false
  var message = "Local only"
}

actor JevLearning {
  typealias Classify = (JevState, String) async throws -> JevResult
  private let directory: URL
  private let classify: Classify
  private let readKey: () throws -> String
  private let saveKey: (String) throws -> Void
  private let deleteKey: () throws -> Void
  private var book = JevBook()
  private var key: String?
  private var pending = [String: JevState]()
  private var order = [String]()
  private var liveTurns = 0
  private var retry = 0, failures = 0, generation = 0
  private var busy = false
  private var status = JevStatus()

  init(directory: URL, classify: @escaping Classify = JevAPI.classify,
       readKey: @escaping () throws -> String = JevKey.local.read,
       saveKey: @escaping (String) throws -> Void = JevKey.local.save,
       deleteKey: @escaping () throws -> Void = JevKey.local.remove) {
    self.directory = directory
    self.classify = classify
    self.readKey = readKey
    self.saveKey = saveKey
    self.deleteKey = deleteKey
  }

  private func file(_ name: String) -> URL { directory.appendingPathComponent("jev-" + name) }
  private func exists(_ name: String) -> Bool { FileManager.default.fileExists(atPath: file(name).path) }
  private func remove(_ name: String) throws {
    if exists(name) { try FileManager.default.removeItem(at: file(name)) }
  }
  private func loadBook(_ now: Int) throws {
    struct Usage: Decodable { let day, attempts, tokens: Int; let revision: String? }
    let source = ["purpose-v4.json", "purpose-v3.json", "purpose-v2.json", "v1.json"].first(where: exists)
    if let source {
      let data = try Data(contentsOf: file(source))
      let usage = try JSONDecoder().decode(Usage.self, from: data)
      if source == "purpose-v4.json", usage.revision == JevAPI.revision {
        book = try JSONDecoder().decode(JevBook.self, from: data)
      } else {
        // Retain daily usage. Only reclassify a pattern when it recurs.
        try remove("apply-v4")
        try remove("roles-v4")
        book = JevBook(day: usage.day, attempts: usage.attempts, tokens: usage.tokens)
      }
    } else {
      try remove("apply-v4")
    }
    book.refresh(now)
    try saveBook()
    for legacy in ["purpose-v3.json", "inbox-v3", "roles-v3", "apply-v3", "enabled", "v1.json", "hints", "inbox", "purpose-v2.json", "roles", "apply-v2", "purpose-inbox"] {
      try remove(legacy)
    }
  }
  private func publishRoles() throws {
    try Data(book.roles.utf8).write(to: file("roles-v4"), options: .atomic)
  }
  private func saveBook() throws {
    try JSONEncoder().encode(book).write(to: file("purpose-v4.json"), options: .atomic)
    try publishRoles()
  }
  private func recordAttempt() throws {
    book.attempts += 1
    do {
      try JSONEncoder().encode(book).write(to: file("purpose-v4.json"), options: .atomic)
    } catch { throw JevError.storage }
  }
  private func snapshot() -> JevStatus {
    status.known = book.entries.count
    status.pending = pending.count
    status.applying = status.enabled && exists("apply-v4")
    status.development = 0
    status.protected = 0
    status.uncertain = 0
    status.tentative = 0
    for entry in book.entries.values {
      switch entry.kind {
      case .uncertain: status.uncertain += 1
      case .build, .browser: status.development += 1
      case .other: status.protected += 1
      }
      if entry.kind != .uncertain && entry.confidence < 0.85 { status.tentative += 1 }
    }
    status.calls = book.attempts
    status.tokens = book.tokens
    return status
  }

  func start() -> JevStatus {
    guard exists("enabled-v4") else {
      if exists("enabled") { status.message = "Verify to enable process names" }
      return status
    }
    do {
      try loadBook(Int(Date().timeIntervalSince1970))
      key = try readKey()
      status.enabled = true
      status.message = "Watching all processes"
    } catch {
      key = nil
      status.enabled = false
      try? remove("apply-v4")
      try? remove("enabled-v4")
      status.message = ((error as? JevError) ?? .storage).rawValue
    }
    return snapshot()
  }

  func connect(_ input: String) async -> JevStatus {
    guard !busy && !status.enabled else { return snapshot() }
    busy = true
    defer { busy = false }
    let value = input.trimmingCharacters(in: .whitespacesAndNewlines)
    do {
      try loadBook(Int(Date().timeIntervalSince1970))
      try recordAttempt()
      let result = try await classify(JevAPI.probe, value)
      try Task.checkCancellation()
      try remove("inbox-v4")
      try remove("apply-v4")
      try saveKey(value)
      do {
        book.tokens += result.tokens
        try saveBook()
        try Data().write(to: file("context-v1"), options: .atomic)
        try Data().write(to: file("enabled-v4"), options: .atomic)
      } catch {
        try? deleteKey()
        throw JevError.storage
      }
      key = value
      retry = 0
      failures = 0
      status.enabled = true
      status.message = "Watching all processes"
    } catch {
      status.message = ((error as? JevError) ?? .unavailable).rawValue
    }
    return snapshot()
  }

  func setApplying(_ value: Bool) -> JevStatus {
    guard status.enabled, exists("enabled-v4") else { return snapshot() }
    do {
      if value {
        try Data().write(to: file("apply-v4"), options: .atomic)
      } else {
        try remove("apply-v4")
      }
    } catch { status.message = JevError.storage.rawValue }
    return snapshot()
  }

  func disconnect() -> JevStatus {
    generation += 1
    key = nil
    order.removeAll()
    pending.removeAll()
    liveTurns = 0
    do {
      try remove("enabled-v4")
      try remove("context-v1")
      try remove("enabled")
      try remove("apply-v3")
      try remove("inbox-v3")
      try remove("roles-v3")
      try remove("apply-v4")
      try remove("roles-v4")
      try remove("inbox-v4")
      try deleteKey()
      status = JevStatus()
    } catch {
      status.message = ((error as? JevError) ?? .storage).rawValue
    }
    return snapshot()
  }

  private func readInbox() -> [(String, JevState, Bool)]? {
    guard let data = try? Data(contentsOf: file("inbox-v4")) else { return nil }
    let text = String(decoding: data, as: UTF8.self)
    let expanded = exists("context-v1")
    return text.split(separator: "\n").compactMap(JevState.parse).filter { expanded || $0.1.context == nil }
  }

  // Only entries returned by Jev count as known. Never read DevQ's patterns file.
  private func ingest(now: Int) -> (Set<String>, Set<String>) {
    var recent = Set<String>(), fresh = Set<String>()
    for (id, state, justStarted) in readInbox() ?? [] {
      if justStarted { fresh.insert(id) }
      recent.insert(id)
      if let cached = book.entries[id] {
        // Persist recency with the next normal save, not on every poll.
        if cached.lastUsed != now { book.entries[id]?.lastUsed = now }
        continue
      }
      if pending[id] == nil {
        guard order.count < JevBook.capacity else { continue }
        order.append(id)
      }
      pending[id] = state
    }
    return (recent, fresh)
  }

  // The timer is for discovering work. Once there is a backlog, use the
  // rest of this poll for up to two more serial decisions. Each tick reads
  // the latest feed and rechecks permission, fairness and retry state.
  func poll() async -> JevStatus {
    let session = generation
    var result = status
    for _ in 0..<3 {
      guard !Task.isCancelled, generation == session else { break }
      let previous = order.count
      let attempts = book.attempts
      result = await tick()
      guard !busy, retry == 0, result.pending > 0,
            book.attempts != attempts || order.count < previous else { break }
    }
    return result
  }

  func tick(now: Int = Int(Date().timeIntervalSince1970)) async -> JevStatus {
    guard let key, status.enabled, exists("enabled-v4") else { return status }
    book.refresh(now)
    let (recent, fresh) = ingest(now: now)
    guard !busy, now >= retry else { return snapshot() }
    if !order.isEmpty && recent.count >= JevBook.capacity && book.entries.count == JevBook.capacity &&
       recent.isSuperset(of: book.entries.keys) {
      status.message = "All cache slots are in use"
      return snapshot()
    }
    // Prefer the current inbox. Reserve every fourth decision for the oldest
    // pending sample so short jobs still get classified during a sustained burst.
    let review = order.first(where: fresh.contains)
    let recentID = liveTurns < 3 ? (review ?? order.first(where: recent.contains)) : nil
    guard let id = recentID ?? order.first, let state = pending[id] else {
      liveTurns = 0
      status.message = "Watching all processes"
      return snapshot()
    }
    // Keep independent cache keys
    // even when multiple pending patterns would send the exact same request.
    let group = order.filter { pending[$0] == state }
    let current = generation
    busy = true
    defer { busy = false }
    do {
      // Separate projects can send identical inputs. Only non-worker answers
      // that cannot authorize a pause may be shared across ticks. Copy its original expiry without renewal.
      let fingerprint = state.fingerprint
      let passive = book.entries.values.first {
        ($0.kind == .uncertain || $0.kind == .other) && $0.passiveInput == fingerprint
      }
      var answer: JevResult?
      if passive == nil {
        guard state.context == nil || exists("context-v1") else {
          order.removeAll { pending[$0]?.context != nil }
          pending = pending.filter { $0.value.context == nil }
          return snapshot()
        }
        try recordAttempt()
        answer = try await classify(state, key)
        guard generation == current, exists("enabled-v4") else { return snapshot() }
      }
      // Another poll may have updated a sample while the network was busy.
      let matches = group.filter { pending[$0] == state }
      // The current feed can change while Jev answers, even between ticks.
      var live = recent
      if book.entries.count + matches.count > JevBook.capacity, let latest = readInbox() {
        live = Set(latest.map { $0.0 })
      }
      if let passive {
        book.store(passive, for: matches, live: live, now: now)
      } else if let answer {
        book.record(answer, for: matches, live: live, now: now, fingerprint: fingerprint)
      }
      for match in matches { pending.removeValue(forKey: match) }
      order.removeAll { pending[$0] == nil }
      liveTurns = recentID == nil ? 0 : (liveTurns + 1) % 4
      try saveBook()
      failures = 0
      status.message = order.isEmpty ? "Watching all processes" : "Classifying processes"
    } catch {
      guard generation == current else { return snapshot() }
      let failure = (error as? JevError) ?? (error is URLError ? .unavailable : .storage)
      failures = min(failures + 1, 8)
      switch failure {
      case .key: retry = Int.max
      case .credit: retry = now + 900
      case .busy: retry = now + max(60, 1 << failures)
      default: retry = now + (1 << failures)
      }
      status.message = failure.rawValue
    }
    return snapshot()
  }
}

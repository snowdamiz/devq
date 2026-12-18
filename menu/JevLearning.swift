import Foundation

struct JevBook: Codable {
  struct Entry: Codable {
    let kind: JevKind
    let confidence: Double
    let expires: Int
    var role: String? {
      guard (0.85...1).contains(confidence) else { return nil }
      switch kind {
      case .build: return "b"
      case .browser: return "a"
      case .worker: return "w"
      case .server: return "s"
      case .session: return "i"
      case .personal: return "p"
      case .system: return "o"
      case .uncertain: return nil
      }
    }
  }
  var entries = [String: Entry]()
  var day = 0, attempts = 0, tokens = 0
  static let dailyLimit = 5000
  static let capacity = 4096

  mutating func refresh(_ now: Int) {
    if day < now / 86400 {
      day = now / 86400
      attempts = 0
      tokens = 0
    }
    entries = entries.filter { $0.value.expires > now }
  }

  mutating func record(_ result: JevResult, for ids: [String], live: Set<String>, now: Int) {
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
      let oldest = idle.sorted { $0.value.expires < $1.value.expires }
      for entry in oldest.prefix(overflow) { entries.removeValue(forKey: entry.key) }
    }
    let entry = Entry(kind: result.kind, confidence: result.confidence, expires: now + 30 * 86400)
    for id in incoming.prefix(max(0, Self.capacity - entries.count)) { entries[id] = entry }
    tokens += result.tokens
  }

  var roles: String {
    entries.compactMap { id, e in
      guard let kind = e.role, id.count == 16, id.allSatisfy(\.isHexDigit) else { return nil }
      return "\(id) \(kind) \(e.expires)\n"
    }.joined()
  }
}

struct JevStatus {
  var enabled = false
  var known = 0, pending = 0, development = 0, protected = 0, calls = 0, tokens = 0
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
       readKey: @escaping () throws -> String = JevKey.read,
       saveKey: @escaping (String) throws -> Void = JevKey.save,
       deleteKey: @escaping () throws -> Void = JevKey.remove) {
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
    if exists("purpose-v2.json") {
      book = try JSONDecoder().decode(JevBook.self, from: Data(contentsOf: file("purpose-v2.json")))
    } else {
      try remove("apply-v2")
      if exists("v1.json") {
        // The old predictions cannot become process roles or reset billing.
        struct Usage: Decodable { let day, attempts, tokens: Int }
        let usage = try JSONDecoder().decode(Usage.self, from: Data(contentsOf: file("v1.json")))
        book = JevBook(day: usage.day, attempts: usage.attempts, tokens: usage.tokens)
      }
    }
    book.refresh(now)
    if exists("v1.json") {
      try saveBook()
      try remove("v1.json")
    }
    try remove("hints")
    try remove("inbox")
  }
  private func publishRoles() throws {
    try Data(book.roles.utf8).write(to: file("roles"), options: .atomic)
  }
  private func saveBook() throws {
    try JSONEncoder().encode(book).write(to: file("purpose-v2.json"), options: .atomic)
    try publishRoles()
  }
  private func chargeAttempt() throws {
    guard book.attempts < JevBook.dailyLimit else { throw JevError.limit }
    book.attempts += 1
    do {
      try JSONEncoder().encode(book).write(to: file("purpose-v2.json"), options: .atomic)
    } catch { throw JevError.storage }
  }
  private func snapshot() -> JevStatus {
    status.known = book.entries.count
    status.pending = pending.count
    status.applying = status.enabled && exists("apply-v2")
    status.development = book.entries.values.filter {
      $0.role != nil && [.build, .worker, .browser].contains($0.kind)
    }.count
    status.protected = book.entries.values.filter {
      $0.role != nil && [.server, .session, .system, .personal].contains($0.kind)
    }.count
    status.calls = book.attempts
    status.tokens = book.tokens
    return status
  }

  func start() -> JevStatus {
    guard exists("enabled") else { return status }
    status.enabled = true
    do {
      try loadBook(Int(Date().timeIntervalSince1970))
      // Re-evaluate the local book on upgrades, even if no new job arrives.
      try publishRoles()
      key = try readKey()
      status.message = "Watching for unfamiliar processes"
    } catch {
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
      let probe = JevState(tool: "other", operation: "unknown", parent: "other",
                           launch: "runner", origin: "standalone", behavior: "leaf")
      try chargeAttempt()
      let result = try await classify(probe, value)
      try Task.checkCancellation()
      try remove("purpose-inbox")
      try remove("apply-v2")
      try saveKey(value)
      do {
        book.tokens += result.tokens
        try saveBook()
        try Data().write(to: file("enabled"), options: .atomic)
      } catch {
        try? deleteKey()
        throw JevError.storage
      }
      key = value
      retry = 0
      failures = 0
      status.enabled = true
      status.message = "Watching for unfamiliar processes"
    } catch {
      status.message = ((error as? JevError) ?? .unavailable).rawValue
    }
    return snapshot()
  }

  func setApplying(_ value: Bool) -> JevStatus {
    guard status.enabled, exists("enabled") else { return snapshot() }
    do {
      if value {
        try Data().write(to: file("apply-v2"), options: .atomic)
      } else {
        try remove("apply-v2")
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
      try remove("enabled")
      try remove("apply-v2")
      try remove("roles")
      try remove("purpose-inbox")
      try deleteKey()
      status = JevStatus()
    } catch {
      status.message = ((error as? JevError) ?? .storage).rawValue
    }
    return snapshot()
  }

  private func readInbox() -> [(String, JevState)]? {
    guard let text = try? String(contentsOf: file("purpose-inbox"), encoding: .utf8) else { return nil }
    return text.split(separator: "\n").compactMap(JevState.parse)
  }

  // Only entries returned by Jev count as known. Never read DevQ's patterns file.
  private func ingest() -> Set<String> {
    var recent = Set<String>()
    for (id, state) in readInbox() ?? [] {
      recent.insert(id)
      guard book.entries[id] == nil else { continue }
      if pending[id] == nil {
        guard order.count < JevBook.capacity else { continue }
        order.append(id)
      }
      pending[id] = state
    }
    return recent
  }

  func tick(now: Int = Int(Date().timeIntervalSince1970)) async -> JevStatus {
    guard let key, status.enabled, exists("enabled") else { return status }
    book.refresh(now)
    let recent = ingest()
    guard !busy, now >= retry else { return snapshot() }
    guard book.attempts < JevBook.dailyLimit else {
      status.message = JevError.limit.rawValue
      return snapshot()
    }
    if !order.isEmpty && recent.count >= JevBook.capacity && book.entries.count == JevBook.capacity &&
       recent.isSuperset(of: book.entries.keys) {
      status.message = "All cache slots are in use"
      return snapshot()
    }
    // Prefer the current inbox. Reserve every fourth decision for the oldest
    // pending sample so short jobs still get classified during a sustained burst.
    let recentID = liveTurns < 3 ? order.first(where: recent.contains) : nil
    guard let id = recentID ?? order.first, let state = pending[id] else {
      liveTurns = 0
      status.message = "Watching for unfamiliar processes"
      return snapshot()
    }
    // Only the six labels in JevState are sent. Keep independent cache keys
    // even when multiple pending patterns would send the exact same request.
    let group = order.filter { pending[$0] == state }
    let current = generation
    busy = true
    defer { busy = false }
    do {
      try chargeAttempt()
      let result = try await classify(state, key)
      guard generation == current, exists("enabled") else { return snapshot() }
      // Another poll may have updated a sample while the network was busy.
      let matches = group.filter { pending[$0] == state }
      // The current feed can change while Jev answers, even between ticks.
      var live = recent
      if book.entries.count + matches.count > JevBook.capacity, let latest = readInbox() {
        live = Set(latest.map { $0.0 })
      }
      book.record(result, for: matches, live: live, now: now)
      for match in matches { pending.removeValue(forKey: match) }
      order.removeAll { pending[$0] == nil }
      liveTurns = recentID == nil ? 0 : (liveTurns + 1) % 4
      try saveBook()
      failures = 0
      status.message = order.isEmpty ? "Watching for unfamiliar processes" : "Classifying processes"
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

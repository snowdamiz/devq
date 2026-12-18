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
  // The controller accepts at most capacity active roles. Retain recently
  // displaced answers in memory only, keyed by the full local identity.
  // Neither the provider input nor a shorter key can restore a worker.
  private enum CodingKeys: CodingKey { case revision, entries, day, attempts, tokens }
  private(set) var displaced: [String: Entry] = [:]

  private mutating func evict(_ id: String) {
    guard let entry = entries.removeValue(forKey: id) else { return }
    if displaced.count >= Self.capacity * 2 {
      let oldest = displaced.sorted { ($0.value.lastUsed ?? 0) < ($1.value.lastUsed ?? 0) }
      for item in oldest.prefix(Self.capacity / 2) { displaced.removeValue(forKey: item.key) }
    }
    displaced[id] = entry
  }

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
        if let oldest = idle.min(by: older) { evict(oldest.key) }
      } else {
        for old in idle.sorted(by: older).prefix(overflow) { evict(old.key) }
      }
    }
    for id in incoming.prefix(max(0, Self.capacity - entries.count)) {
      displaced.removeValue(forKey: id)
      entries[id] = entry
    }
  }

  func passiveAnswer(_ fingerprint: String, now: Int) -> Entry? {
    func matches(_ entry: Entry) -> Bool {
      entry.passiveInput == fingerprint && entry.expires > now &&
        (entry.kind == .uncertain || entry.kind == .other)
    }
    return entries.values.first(where: matches) ?? displaced.values.first(where: matches)
  }

  var roles: String {
    entries.compactMap { id, e in
      guard id.count == 16, id.allSatisfy(\.isHexDigit) else { return nil }
      let kind = e.role ?? "u"
      return "\(id) \(kind) \(Int(e.confidence * 1000)) \(e.expires)\n"
    }.joined()
  }
}

struct JevStatus: Equatable {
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
  static let maximumReviews = 6
  private var inFlight = [JevState]()
  private var cooldown = [String: Int]()
  private var transportFailures = 0
  private var inboxBytes: Data?
  private var decoded = [(String, JevState, Bool)]()
  private var lastRefresh = -1
  private let lanes: Int
  private var status = JevStatus()

  init(directory: URL, lanes: Int = 1, classify: @escaping Classify = JevAPI.classify,
       readKey: @escaping () throws -> String = JevKey.local.read,
       saveKey: @escaping (String) throws -> Void = JevKey.local.save,
       deleteKey: @escaping () throws -> Void = JevKey.local.remove) {
    self.directory = directory
    self.lanes = min(Self.maximumReviews, max(1, lanes))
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
  private func recordAttempt(_ count: Int = 1) throws {
    book.attempts += count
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
    inFlight.removeAll()
    cooldown.removeAll()
    transportFailures = 0
    inboxBytes = nil
    decoded.removeAll()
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
    if data != inboxBytes {
      inboxBytes = data
      decoded = String(decoding: data, as: UTF8.self).split(separator: "\n").compactMap(JevState.parse)
    }
    return exists("context-v1") ? decoded : decoded.filter { $0.1.context == nil }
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

  // One lane per distinct provider input. A slow answer cannot prevent a
  // different launch from using a free lane. In-flight duplicates join the
  // original request, including those observed during an await.
  private struct Request {
    let state: JevState
    let fingerprint: String
  }

  private func failure(_ error: Error, now: Int, input: String? = nil) {
    let reason = (error as? JevError) ?? (error is URLError ? .unavailable : .storage)
    // A bad answer affects only this input. Give transient network
    // errors a short local retry, then back off a sustained outage.
    if let input, reason == .format || reason == .unavailable {
      if cooldown.count < JevBook.capacity {
        cooldown[input] = now + (reason == .format ? 300 : 2)
        transportFailures += 1
        if transportFailures < 3 { return }
      }
    }
    failures = min(failures + 1, 8)
    let deadline: Int
    switch reason {
    case .key: deadline = Int.max
    case .credit: deadline = now + 900
    case .busy: deadline = now + max(60, 1 << failures)
    default: deadline = now + (1 << failures)
    }
    if deadline >= retry {
      retry = deadline
      status.message = reason.rawValue
    }
  }

  private func accept(_ state: JevState, cached: JevBook.Entry? = nil, answer: JevResult? = nil,
                      fingerprint: String, recent: Set<String>, now: Int) {
    let matches = order.filter { pending[$0] == state }
    if let cached {
      book.store(cached, for: matches, live: recent, now: now)
    } else if let answer {
      book.record(answer, for: matches, live: recent, now: now, fingerprint: fingerprint)
    }
    for match in matches { pending.removeValue(forKey: match) }
    order.removeAll { pending[$0] == nil }
  }

  func poll() async -> JevStatus {
    let session = generation
    var update = status
    // Refill free slots without waiting for another UI timer. All polls
    // share the same bound, including when one batch has a slow reply.
    for _ in 0..<3 {
      guard !Task.isCancelled, generation == session else { break }
      let previous = order.count, attempts = book.attempts
      update = await tick()
      guard retry == 0, update.pending > 0, book.attempts != attempts || order.count < previous else { break }
    }
    return update
  }

  func tick(now: Int = Int(Date().timeIntervalSince1970)) async -> JevStatus {
    guard let key, status.enabled, exists("enabled-v4") else { return status }
    let refresh = lastRefresh != now
    if refresh {
      book.refresh(now)
      cooldown = cooldown.filter { $0.value > now }
      lastRefresh = now
    }
    let (recent, fresh) = ingest(now: now)
    if !refresh && order.isEmpty && retry == 0 { return status }
    guard !busy else { return snapshot() }
    if !exists("context-v1") {
      order.removeAll { pending[$0]?.context != nil }
      pending = pending.filter { $0.value.context == nil }
    }
    let session = generation
    var batch = [Request]()
    let available = now >= retry ? lanes - inFlight.count : 0
    // Resolve cached answers independently of the network. A hit needs
    // neither a free request slot nor permission to retry the provider.
    var deferred = Set<String>()
    let atCapacity = recent.count >= JevBook.capacity && book.entries.count == JevBook.capacity &&
      recent.isSuperset(of: book.entries.keys)
    if atCapacity && !order.isEmpty {
      status.message = "All cache slots are in use"
      return snapshot()
    }
    // Bound local work per pass while still considering a fresh launch
    // behind a large backlog. A hit never consumes a network slot.
    var localHits = 0
    while localHits < 48 {
      let ready = order.filter { id in
        guard !deferred.contains(id), let state = pending[id] else { return false }
        return !inFlight.contains(state) && !batch.contains { $0.state == state }
      }
      let live = liveTurns < 3 ? (ready.first(where: fresh.contains) ?? ready.first(where: recent.contains)) : nil
      guard let id = live ?? ready.first, let state = pending[id] else { break }
      let fingerprint = state.fingerprint
      if let old = book.displaced[id], old.expires > now {
        book.store(old, for: [id], live: recent, now: now)
        pending.removeValue(forKey: id)
        order.removeAll { $0 == id }
        localHits += 1
      } else if let passive = book.passiveAnswer(fingerprint, now: now) {
        accept(state, cached: passive, fingerprint: fingerprint, recent: recent, now: now)
        localHits += 1
      } else if cooldown[fingerprint] != nil || batch.count >= available {
        deferred.insert(id)
        if deferred.count >= 64 { break }
      } else {
        // Reserve every fourth start for the oldest pending input.
        liveTurns = live == nil ? 0 : liveTurns + 1
        batch.append(Request(state: state, fingerprint: fingerprint))
      }
    }
    let dirty = localHits > 0
    do {
      if !batch.isEmpty { try recordAttempt(batch.count) }
      else if dirty { try saveBook() }
      if dirty && !batch.isEmpty { try publishRoles() }
    } catch {
      failure(JevError.storage, now: now)
      return snapshot()
    }
    inFlight += batch.map(\.state)
    let classify = self.classify
    let enabled = file("enabled-v4"), context = file("context-v1")
    await withTaskGroup(of: (Request, Result<JevResult, Error>).self) { group in
      for request in batch {
        group.addTask {
          do {
            try Task.checkCancellation()
            guard FileManager.default.fileExists(atPath: enabled.path),
                  request.state.context == nil || FileManager.default.fileExists(atPath: context.path)
            else { throw CancellationError() }
            return (request, .success(try await classify(request.state, key)))
          } catch { return (request, .failure(error)) }
        }
      }
      for await (request, result) in group {
        guard generation == session else { continue }
        inFlight.removeAll { $0 == request.state }
        guard !Task.isCancelled, exists("enabled-v4"), request.state.context == nil || exists("context-v1") else { continue }
        do {
          let answer = try result.get()
          let (current, _) = ingest(now: now)
          accept(request.state, answer: answer, fingerprint: request.fingerprint, recent: current, now: now)
          try saveBook()
          // A concurrent successful reply must never undo a rate limit.
          transportFailures = 0
          if retry <= now { failures = 0; retry = 0 }
        } catch { failure(error, now: now, input: request.fingerprint) }
      }
    }
    guard generation == session else { return status }
    if order.isEmpty { liveTurns = 0 }
    if retry == 0 {
      status.message = order.isEmpty ? "Watching all processes" :
        (!cooldown.isEmpty && deferred.count == order.count ? "Retrying incomplete reviews later" : "Classifying processes")
    }
    return snapshot()
  }
}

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

  // Only protective and uncertain answers may be copied between keys.
  // Build once per pass so a long queue never needs a scan limit.
  func passiveAnswers(now: Int) -> [String: Entry] {
    var result = [String: Entry]()
    for source in [entries, displaced] {
      for entry in source.values {
        guard let input = entry.passiveInput, entry.expires > now,
              entry.kind == .uncertain || entry.kind == .other else { continue }
        if result[input] == nil { result[input] = entry }
      }
    }
    return result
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
  typealias ClassifyGroup = ([JevState], String) async throws -> [JevResult]
  private let classifyGroup: ClassifyGroup?
  private let directory: URL
  private let classify: Classify
  private let reviewParent: Classify?
  private let verifyService: Classify?
  private let readKey: () throws -> String
  private let saveKey: (String) throws -> Void
  private let deleteKey: () throws -> Void
  private var book = JevBook()
  private var key: String?
  private var pending = [String: Request]()
  private var order = [String]()
  private var liveTurns = 0
  private var retry = 0, failures = 0, generation = 0
  private var busy = false
  static let maximumReviews = 6
  private var activeRequests = 0
  private var singleUntil = 0
  private var inFlight = [JevState]()
  private var cooldown = [String: Int]()
  private var transportFailures = 0
  private var inboxBytes: Data?
  private var decoded = [(String, JevState, Bool)]()
  private var lastRefresh = -1
  private let lanes: Int
  private var status = JevStatus()

  init(directory: URL, lanes: Int = 1, classify: @escaping Classify = JevAPI.classify,
       reviewParent: Classify? = nil, classifyGroup: ClassifyGroup? = nil,
       verifyService: Classify? = nil,
       readKey: @escaping () throws -> String = JevKey.local.read,
       saveKey: @escaping (String) throws -> Void = JevKey.local.save,
       deleteKey: @escaping () throws -> Void = JevKey.local.remove) {
    self.directory = directory
    self.lanes = min(Self.maximumReviews, max(1, lanes))
    self.classify = classify
    self.reviewParent = reviewParent
    self.verifyService = verifyService
    self.classifyGroup = classifyGroup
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
    activeRequests = 0
    singleUntil = 0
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
      if pending[id]?.state != state {
        pending[id] = Request(state: state, fingerprint: state.fingerprint, group: classifyGroup == nil ? nil : state.groupKey)
      }
    }
    return (recent, fresh)
  }

  // One lane per HTTP request. A slow answer cannot prevent a
  // different launch from using a free lane. In-flight duplicates join the
  // original request, including those observed during an await.
  private struct Request {
    let state: JevState
    let fingerprint: String
    let group: JevState.GroupKey?
  }

  private func failure(_ error: Error, now: Int, input: String? = nil) {
    let reason = (error as? JevError) ?? (error is URLError ? .unavailable : .storage)
    // A bad answer affects only this input. Give transient network
    // errors a short local retry, then back off a sustained outage.
    if let input, reason == .format {
      cooldown[input] = now + 300
      return
    }
    if let input, reason == .unavailable {
      cooldown[input] = now + 2
      transportFailures += 1
      // Concurrent failures during one outage are one backoff interval.
      if transportFailures < 3 || now < retry { return }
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
    let matches = order.filter { pending[$0]?.state == state }
    if let cached {
      book.store(cached, for: matches, live: recent, now: now)
    } else if let answer {
      book.record(answer, for: matches, live: recent, now: now, fingerprint: fingerprint)
    }
    for match in matches { pending.removeValue(forKey: match) }
    order.removeAll { pending[$0] == nil }
  }

  private func canReview(_ state: JevState, session: Int) -> Bool {
    !Task.isCancelled && generation == session && status.enabled && exists("enabled-v4") &&
      (state.context == nil || exists("context-v1"))
  }

  private func review(_ request: Request, key: String, session: Int, now: Int) async throws -> JevResult {
    let state = request.state
    guard canReview(state, session: session) else { throw CancellationError() }
    var answer = try await classify(state, key)
    if answer.kind == .uncertain, state.context?.childExecutables.isEmpty == false, let reviewParent {
      answer = try await followUp(request, after: answer, using: reviewParent, key: key, session: session, now: now)
    }
    // Require two Jev decisions before trusting a worker label for a bundled
    // process with a socket. This never promotes a protected or unknown job.
    guard answer.kind == .build && state.needsServiceCheck else { return answer }
    guard let verifyService else { return JevResult(kind: .uncertain, confidence: 0, tokens: answer.tokens) }
    let confirmation = try await followUp(request, after: answer, using: verifyService, key: key, session: session, now: now)
    if confirmation.kind == .other { return confirmation }
    return JevResult(kind: confirmation.kind == .build ? .build : .uncertain,
                     confidence: min(answer.confidence, confirmation.confidence), tokens: confirmation.tokens)
  }

  private func followUp(_ request: Request, after answer: JevResult, using classify: Classify,
                        key: String, session: Int, now: Int) async throws -> JevResult {
    guard canReview(request.state, session: session) else { throw CancellationError() }
    guard now >= retry else { return JevResult(kind: .uncertain, confidence: 0, tokens: answer.tokens) }
    book.tokens += answer.tokens
    try recordAttempt()
    do {
      return try await classify(request.state, key)
    } catch {
      guard canReview(request.state, session: session) else { throw error }
      failure(error, now: now, input: request.fingerprint)
      return JevResult(kind: .uncertain, confidence: 0, tokens: 0)
    }
  }

  private func reviewPacket(_ packet: [Request], key: String, session: Int, now: Int) async throws -> [JevResult] {
    if packet.count == 1 {
      return [try await review(packet[0], key: key, session: session, now: now)]
    }
    guard let classifyGroup, packet.allSatisfy({ canReview($0.state, session: session) })
    else { throw CancellationError() }
    return try await classifyGroup(packet.map(\.state), key)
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
      order.removeAll { pending[$0]?.state.context != nil }
      pending = pending.filter { $0.value.state.context == nil }
    }
    let session = generation
    var batch = [[Request]]()
    let available = now >= retry ? lanes - activeRequests : 0
    // Resolve cached answers independently of the network. A hit needs
    // neither a free request slot nor permission to retry the provider.
    func full() -> Bool {
      recent.count >= JevBook.capacity && book.entries.count == JevBook.capacity &&
        recent.isSuperset(of: book.entries.keys)
    }
    if full() && !order.isEmpty {
      status.message = "All cache slots are in use"
      return snapshot()
    }
    var localHits = 0
    var ready = [String]()
    var deferred = 0
    var passive: [String: JevBook.Entry]?
    for id in order {
      guard let request = pending[id], !inFlight.contains(request.state) else { continue }
      if let old = book.displaced[id], old.expires > now {
        guard localHits < 48 else { continue }
        book.store(old, for: [id], live: recent, now: now)
        pending.removeValue(forKey: id)
        localHits += 1
      } else {
        if passive == nil { passive = book.passiveAnswers(now: now) }
        if let cached = passive?[request.fingerprint] {
          guard localHits < 48 else { continue }
          accept(request.state, cached: cached, fingerprint: request.fingerprint, recent: recent, now: now)
          localHits += 1
        } else if cooldown[request.fingerprint] != nil {
          deferred += 1
        } else if available > 0 {
          ready.append(id)
        }
      }
    }
    if localHits > 0 { order.removeAll { pending[$0] == nil } }
    // Only paid requests consume a turn. Reserve every fourth start for
    // the oldest input, even during a continuous stream of new launches.
    while batch.count < available && !ready.isEmpty && !full() {
      let live = liveTurns < 3 ? (ready.first(where: fresh.contains) ?? ready.first(where: recent.contains)) : nil
      guard let id = live ?? ready.first, let request = pending[id] else { break }
      liveTurns = live == nil ? 0 : liveTurns + 1
      // Never delay a launch to form a group. Fill spare space only from
      // compatible inputs already pending in this turn of the queue.
      var group = [request]
      if let key = request.group, now >= singleUntil {
        var bytes = request.state.context?.command.utf8.count ?? 0
        for other in ready {
          guard group.count < JevAPI.groupSize else { break }
          guard let next = pending[other], next.group == key,
                !group.contains(where: { $0.state == next.state }) else { continue }
          let size = next.state.context?.command.utf8.count ?? 0
          guard bytes + size <= JevAPI.commandBudget else { continue }
          group.append(next)
          bytes += size
        }
      }
      batch.append(group)
      ready.removeAll { id in group.contains { $0.state == pending[id]?.state } }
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
    activeRequests += batch.count
    inFlight += batch.flatMap { $0.map(\.state) }
    let started = ProcessInfo.processInfo.systemUptime
    await withTaskGroup(of: ([Request], Result<[JevResult], Error>).self) { group in
      for packet in batch {
        group.addTask {
          do {
            let answers = try await self.reviewPacket(packet, key: key, session: session, now: now)
            return (packet, .success(answers))
          } catch { return (packet, .failure(error)) }
        }
      }
      for await (packet, result) in group {
        guard generation == session else { continue }
        activeRequests -= 1
        inFlight.removeAll { state in packet.contains { $0.state == state } }
        guard packet.allSatisfy({ canReview($0.state, session: session) }) else { continue }
        let received = now + Int(ProcessInfo.processInfo.systemUptime - started)
        do {
          let answers = try result.get()
          guard answers.count == packet.count else { throw JevError.format }
          let (current, _) = ingest(now: received)
          for (request, answer) in zip(packet, answers) {
            accept(request.state, answer: answer, fingerprint: request.fingerprint, recent: current, now: received)
          }
          try saveBook()
          // A concurrent successful reply must never undo a rate limit.
          transportFailures = 0
          if retry <= now { failures = 0; retry = 0 }
        } catch {
          if packet.count > 1 && error as? JevError == .format {
            // Keep every input pending. Use the independent single-question
            // route until the provider is accepting grouped requests again.
            singleUntil = received + 300
          } else {
            failure(error, now: received, input: packet[0].fingerprint)
            if packet.count > 1 && (error is URLError || error as? JevError == .unavailable) {
              for request in packet.dropFirst() { cooldown[request.fingerprint] = received + 2 }
            }
          }
        }
      }
    }
    guard generation == session else { return status }
    if order.isEmpty { liveTurns = 0 }
    if retry == 0 {
      status.message = order.isEmpty ? "Watching all processes" :
        (deferred == order.count ? "Retrying incomplete reviews later" : "Classifying processes")
    }
    return snapshot()
  }
}

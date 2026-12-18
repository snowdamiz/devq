import CoreGraphics
import Foundation

struct PanelPlacement {
  static let size = CGSize(width: 390, height: 578)
  static let extraHeight: CGFloat = 18
  static func contentSize(floating: Bool) -> CGSize {
    CGSize(width: size.width, height: size.height + (floating ? extraHeight : 0))
  }
  let origin: CGPoint
  // Keep the transparent host still while the visible surface expands below the grip.
  var hostOrigin: CGPoint { CGPoint(x: origin.x, y: origin.y - Self.extraHeight) }

  init(button: CGRect, visible: CGRect) {
    let x = min(button.midX - Self.size.width / 2, visible.maxX - Self.size.width - 6)
    let y = min(button.minY, visible.maxY) - Self.size.height - 6
    origin = CGPoint(x: max(visible.minX + 6, x), y: max(visible.minY, y))
  }

  func hasDetached(at point: CGPoint) -> Bool {
    hypot(point.x - origin.x, point.y - origin.y) >= 3
  }
}

struct Worker: Identifiable {
  let id: Int
  let kind: String
  let cores: Double
  let mib: Int
  let name: String
  let detail: String
  let tree: Bool

  init?(_ line: Substring) {
    let cols = line.split(maxSplits: 6, whereSeparator: { $0 == " " })
    guard cols.count == 7, let pid = Int(cols[0]), let cpu = Double(cols[2]),
      let ram = Int(cols[3])
    else { return nil }
    id = pid
    kind = String(cols[1])
    cores = cpu
    mib = ram
    tree = cols[4] == "tree"
    let group = tree || cols[4] == "family"
    let parts = String(cols[6]).components(separatedBy: group ? "  [" : "  #")
    name = parts[0].trimmingCharacters(in: .whitespaces)
    if group && parts.count == 2 {
      detail = String(parts[1].dropLast()).replacingOccurrences(of: ", parent ", with: " · via PID ")
        .replacingOccurrences(of: ", PID ", with: " · PID ")
    } else {
      detail = parts.count > 1 ? "#" + parts[1].replacingOccurrences(of: "  ", with: " · ") : ""
    }
  }

  var footprint: String {
    mib >= 1024 ? String(format: "%.1f GiB", Double(mib) / 1024) : "\(mib) MiB"
  }
}

struct Sample {
  let date: Double
  let cpu: Double
}

struct Snapshot {
  var online = false
  var cpu = 0.0, load = 0.0, swap = 0.0, swapUsed = 0.0, lag = 0.0, budget = 0.0
  var pressure = 0, learned = 0, cores = 0
  var completedPerMinute: Int?
  var jevMode: String?
  var jevScanned: Int?, jevAnswered: Int?, jevWorkers: Int?, jevUncertain: Int?, jevOverflow: Int?
  var jevBrowsers: Int?
  struct LiveRoles {
    let total, reviewed, development, uncertain: Int
    var protected: Int { reviewed - development - uncertain }
    var pending: Int { total - reviewed }
  }
  var liveRoles: LiveRoles? {
    guard online, jevMode == "apply" || jevMode == "observe",
      let total = jevScanned, let reviewed = jevAnswered, let workers = jevWorkers,
      let browsers = jevBrowsers, let uncertain = jevUncertain,
      reviewed <= total, uncertain <= reviewed, workers <= reviewed - uncertain,
      browsers <= reviewed - uncertain - workers else { return nil }
    return LiveRoles(total: total, reviewed: reviewed, development: workers + browsers, uncertain: uncertain)
  }
  var jevQueued: Int?, jevProtected: Int?, jevEligible: Int?, jevTimeouts: Int?
  var jevImpactHelp: String {
    guard let eligible = jevEligible, let timeouts = jevTimeouts else {
      return "Jobs paused or protected by Jev since the controller started."
    }
    return "\(eligible) workers qualified for scheduling. \(timeouts) missed the initial review window and kept running."
  }
  var ram = 0.0, jobCPU = 0.0, charged = 0.0
  var systemCPU: Double?
  var otherCPU = 0.0
  var gate = "offline", thermal = "unknown", protection = "none"
  var gateTitle: String {
    switch protection {
    case "heat": return thermal == "critical" ? "Critical heat" : "Thermal hold"
    case "lid": return "Closed-lid hold"
    case "cooling": return "Cooling down"
    default:
      if waiting.first?.detail.hasSuffix("memory budget") == true { return "Memory limit" }
      if gate == "open", !waiting.isEmpty { return "Pacing jobs" }
      return ["open": "Queue open", "paced": "Pacing jobs", "waiting": "Holding jobs"][gate] ?? gate
    }
  }
  var workers = [Worker]()
  var waiting: [Worker] { workers.filter { $0.kind == "waiting" } }
  var running: [Worker] { workers.filter { ["running", "priority"].contains($0.kind) } }
  var observed: [Worker] { workers.filter { $0.kind == "accounted" } }
  var jobs: [Worker] {
    (running + observed + workers.filter { $0.kind == "observing" && $0.cores >= 0.1 })
      .sorted { $0.cores == $1.cores ? $0.mib > $1.mib : $0.cores > $1.cores }
  }
  var others: [Worker] { workers.filter { $0.kind == "other" } }
  var jobPercent: Int { Int(min(cpu, max(0, jobCPU)).rounded()) }
  var systemPercent: Int {
    min(Int(cpu.rounded()) - jobPercent, Int((systemCPU ?? 0).rounded()))
  }
  var otherPercent: Int {
    let remaining = Int(cpu.rounded()) - jobPercent - systemPercent
    return systemCPU == nil ? remaining : min(remaining, Int(otherCPU.rounded()))
  }
  var unassignedPercent: Int { Int(cpu.rounded()) - jobPercent - systemPercent - otherPercent }
  var initialTab: Int { !waiting.isEmpty ? 1 : jobs.isEmpty && !others.isEmpty ? 2 : 0 }

  init(_ text: String = "") {
    let lines = text.split(separator: "\n")
    guard lines.count >= 6, lines[0].hasPrefix("DevQ "),
      lines[1].hasPrefix("CPU "), lines[2].hasPrefix("Admission ")
    else { return }
    let metrics = lines.prefix(5).map { $0.split(separator: " ") }
    guard metrics[0].count >= 6, metrics[1].count >= 19, metrics[2].count >= 6,
      metrics[4].count >= 8
    else { return }
    func value(_ line: Int, _ i: Int) -> Double {
      Double(metrics[line][i].replacingOccurrences(of: "%", with: "")) ?? 0
    }
    let head = metrics[0]
    cores = Int(head[head.count - 5]) ?? 0
    ram = Double(head[head.count - 3]) ?? 0
    cpu = value(1, 1)
    load = value(1, 3)
    swap = value(1, 6)
    swapUsed = value(1, 10)
    lag = value(1, 14)
    pressure = Int(metrics[1].last!) ?? 0
    gate = String(metrics[2][1])
    budget = value(2, 4)
    let admission = metrics[2]
    if let i = admission.firstIndex(of: "Thermal"), i + 1 < admission.count {
      thermal = String(admission[i + 1])
    }
    if let i = admission.firstIndex(of: "Protection"), i + 1 < admission.count {
      protection = String(admission[i + 1])
    }
    if let i = metrics[3].firstIndex(of: "Completed/min"), i + 1 < metrics[3].count,
      let count = Int(metrics[3][i + 1]), count >= 0 {
      completedPerMinute = count
    }
    for i in metrics[3].indices where metrics[3][i] == "Jev" && i + 2 < metrics[3].count {
      if metrics[3][i + 1] == "mode" { jevMode = String(metrics[3][i + 2]) }
      guard let count = Int(metrics[3][i + 2]), count >= 0 else { continue }
      if metrics[3][i + 1] == "scanned" { jevScanned = count }
      if metrics[3][i + 1] == "answered" { jevAnswered = count }
      if metrics[3][i + 1] == "browsers" { jevBrowsers = count }
      if metrics[3][i + 1] == "workers" { jevWorkers = count }
      if metrics[3][i + 1] == "uncertain" { jevUncertain = count }
      if metrics[3][i + 1] == "overflow" { jevOverflow = count }
      if metrics[3][i + 1] == "queued" { jevQueued = count }
      if metrics[3][i + 1] == "protected" { jevProtected = count }
      if metrics[3][i + 1] == "eligible" { jevEligible = count }
      if metrics[3][i + 1] == "timeouts" { jevTimeouts = count }
    }
    learned = Int(metrics[4][7]) ?? 0
    workers = lines.dropFirst(6).compactMap(Worker.init)
    let counts = metrics[4]
    if let i = counts.firstIndex(of: "Jobs"), i + 1 < counts.count {
      jobCPU = value(4, i + 1)
    } else if cores > 0 {
      jobCPU = jobs.reduce(0) { $0 + $1.cores } * 100 / Double(cores)
    }
    if let i = counts.firstIndex(of: "System"), i + 1 < counts.count,
      let j = counts.firstIndex(of: "Other"), j + 1 < counts.count,
      counts.contains("Unassigned"), (0...100).contains(value(4, i + 1)),
      (0...100).contains(value(4, j + 1)) {
      systemCPU = value(4, i + 1)
      otherCPU = value(4, j + 1)
    }
    if let i = counts.firstIndex(of: "Charged"), i + 1 < counts.count {
      charged = value(4, i + 1)
    }
    online = true
  }
}

struct Limits: Equatable {
  var numbers: [Double]
  init?(_ raw: Data) {
    let tokens = String(decoding: raw, as: UTF8.self).split(whereSeparator: \.isWhitespace)
    let values = tokens.compactMap { Double($0) }
    guard values.count == 8, values.allSatisfy(\.isFinite) else { return nil }
    numbers = Array(values.prefix(6))
  }
  var valid: Bool {
    numbers[0] > 0 && numbers[0] < numbers[1] && numbers[1] < 10000 && numbers[2] > 0
      && numbers[2] < numbers[3] && numbers[3] < 1e6 && numbers[4] >= 0 && numbers[5] > 0
      && numbers[5] < 10000
  }
}

struct Policy {
  let value: Limits
  let automatic: Limits
  let manual: Bool
  let token: String

  init?(directory: URL) {
    let baseURL = directory.appendingPathComponent("policy.automatic")
    guard let raw = try? Data(contentsOf: directory.appendingPathComponent("policy")),
      let current = Limits(raw)
    else { return nil }
    let base = try? Data(contentsOf: baseURL)
    self.value = current
    self.manual = base != nil
    self.automatic = base.flatMap(Limits.init) ?? current
    self.token = (raw + Data([0]) + (base ?? Data())).base64EncodedString()
  }
}

enum Local {
  static let home = FileManager.default.homeDirectoryForCurrentUser
  static let directory = home.appendingPathComponent(".local/state/devq")

  static func snapshot() -> Snapshot {
    let url = directory.appendingPathComponent("status")
    guard
      let stamp = try? url.resourceValues(forKeys: [.contentModificationDateKey])
        .contentModificationDate,
      abs(stamp.timeIntervalSinceNow) < 10, let raw = try? String(contentsOf: url, encoding: .utf8)
    else { return Snapshot() }
    return Snapshot(raw)
  }

  static func samples(window: Int) -> [Sample] {
    var rows = [Sample]()
    let from = Date().timeIntervalSince1970 - Double(window * 60)
    for name in ["history.csv", "history.previous.csv"] {
      let url = directory.appendingPathComponent(name)
      guard let file = try? FileHandle(forReadingFrom: url) else { continue }
      defer { try? file.close() }
      guard let end = try? file.seekToEnd() else { continue }
      let size = UInt64(window * 60 * 80 + 4096)
      try? file.seek(toOffset: end > size ? end - size : 0)
      guard let data = try? file.readToEnd() else { continue }
      for line in String(decoding: data, as: UTF8.self).split(separator: "\n").dropFirst() {
        let cols = line.split(separator: ",", maxSplits: 4)
        guard cols.count == 5, let t = Double(cols[0]), t >= from,
          let cpu = Double(cols[3]), (0...100).contains(cpu)
        else { continue }
        rows.append(Sample(date: t, cpu: cpu))
      }
      if let first = rows.first, first.date <= from + 8 { break }
    }
    return rows.sorted { $0.date < $1.date }
  }
}

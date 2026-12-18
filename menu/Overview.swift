import AppKit
import SwiftUI

final class Dashboard: ObservableObject {
  @Published var current = Local.snapshot()
  @Published var samples = [Sample]()
  @Published var window = 5
  @Published var policy = Policy(directory: Local.directory)
  @Published var draft = [Double]()
  @Published var manual = false
  @Published var fields = [String]()
  @Published var editing = false
  @Published var configuringJev = false
  let jev = JevController()
  @Published var floating = false
  @Published var message: String?
  @Published var applying = false
  @Published var tab = 0
  var open = false
  var updateItem: ((Snapshot) -> Void)?
  var quit: () -> Void = {}
  var close: () -> Void = {}
  var lastRead: Date = .distantPast

  private var reading = false
  private var revision = 0

  func poll() {
    guard !reading else { return }
    reading = true
    let requested = revision
    let range = window
    let readSamples = open && Date().timeIntervalSince(lastRead) >= 3.8
    let readPolicy = open && !editing
    DispatchQueue.global(qos: .utility).async { [weak self] in
      let snap = Local.snapshot()
      let history = readSamples ? Local.samples(window: range) : nil
      let limits = readPolicy ? Policy(directory: Local.directory) : nil
      DispatchQueue.main.async { [weak self] in
        guard let self else { return }
        self.reading = false
        // An explicit refresh wins over a pending read.
        guard self.revision == requested else { return }
        self.updateItem?(snap)
        guard self.open else { return }
        self.current = snap
        if readPolicy && !self.editing { self.policy = limits }
        if let history, self.window == range {
          self.samples = history
          self.lastRead = Date()
        }
      }
    }
  }

  func refresh(_ force: Bool = false) {
    revision &+= 1
    let snap = Local.snapshot()
    updateItem?(snap)
    guard open else { return }
    current = snap
    if !editing { policy = Policy(directory: Local.directory) }
    if force || Date().timeIntervalSince(lastRead) >= 3.8 {
      samples = Local.samples(window: window)
      lastRead = Date()
    }
  }

  func edit() {
    guard let p = policy else { return }
    draft = p.value.numbers
    fields = draft.prefix(4).map { String(format: "%g", $0) }
    manual = p.manual
    message = nil
    editing = true
  }

  func apply() {
    guard let p = policy, !applying else { return }
    guard let script = Bundle.main.path(forResource: "tune", ofType: "py") else {
      message = "The DevQ tuning helper is missing."
      return
    }
    applying = true
    message = nil
    let args =
      ["-I", script, manual ? "manual" : "automatic", p.token]
      + (manual ? draft.map { String($0) } : [])
    DispatchQueue.global(qos: .userInitiated).async {
      let process = Process()
      process.executableURL = URL(fileURLWithPath: "/usr/bin/python3")
      process.arguments = args
      let pipe = Pipe()
      process.standardError = pipe
      process.standardOutput = FileHandle.nullDevice
      var problem: String?
      do {
        try process.run()
        let data = pipe.fileHandleForReading.readDataToEndOfFile()
        process.waitUntilExit()
        if process.terminationStatus != 0 {
          problem = String(decoding: data, as: UTF8.self).trimmingCharacters(
            in: .whitespacesAndNewlines)
        }
      } catch { problem = error.localizedDescription }
      let error = problem
      DispatchQueue.main.async {
        self.applying = false
        if let error {
          self.message = error.isEmpty ? "Couldn't update policy." : error
        } else {
          self.policy = Policy(directory: Local.directory)
          self.editing = false
          self.refresh(true)
        }
      }
    }
  }
}

struct RangeSwitch: View {
  @ObservedObject var model: Dashboard
  var body: some View {
    Segmented(
      options: [5, 15, 60], selection: model.window,
      describe: { "Last \($0) minutes" },
      select: { span in
        model.window = span
        model.refresh(true)
      }
    ) { span, chosen in
      Text(span == 60 ? "1h" : "\(span)m")
        .font(Scale.caption.weight(chosen ? .semibold : .medium)).monospacedDigit()
    }
    .frame(width: 114, height: 22)
  }
}

struct Trace: View {
  let points: [Sample]
  let minutes: Int

  var body: some View {
    let now = Date().timeIntervalSince1970
    let floorValue = max(0, min(80, floor(((points.map(\.cpu).min() ?? 0) - 6) / 20) * 20))
    Canvas { context, size in
      let left = 26.0
      let right = size.width - 5
      let top = 6.0
      let height = size.height - top * 2
      let span = Double(minutes * 60)
      for fraction in [0.0, 0.5, 1.0] {
        let y = top + height * fraction
        let value = Int(100 - (100 - floorValue) * fraction)
        let text = Text("\(value)").font(Scale.micro.monospacedDigit()).foregroundColor(.secondary)
        context.draw(text, at: CGPoint(x: 0, y: y), anchor: .leading)
        var path = Path()
        path.move(to: .init(x: left, y: y))
        path.addLine(to: .init(x: right, y: y))
        context.stroke(
          path, with: .color(.primary.opacity(fraction == 1 ? 0.14 : 0.07)),
          style: .init(lineWidth: 0.5, dash: fraction == 1 ? [] : [2, 3]))
      }
      let baseline = top + height
      let fill = GraphicsContext.Shading.linearGradient(
        Gradient(colors: [Theme.accent.opacity(0.22), Theme.accent.opacity(0)]),
        startPoint: CGPoint(x: 0, y: top), endPoint: CGPoint(x: 0, y: baseline))
      var curve = Path()
      var start: CGPoint?
      var last: CGPoint?
      var previous = 0.0
      func finish(_ c: inout GraphicsContext) {
        guard let p = start, let end = last else { return }
        var area = curve
        area.addLine(to: .init(x: end.x, y: baseline))
        area.addLine(to: .init(x: p.x, y: baseline))
        area.closeSubpath()
        c.fill(area, with: fill)
        c.stroke(
          curve, with: .color(Theme.accent),
          style: .init(lineWidth: 1.5, lineCap: .round, lineJoin: .round))
      }
      for s in points where s.date >= now - span && s.date <= now + 1 {
        if s.date - previous > 12 {
          finish(&context)
          curve = Path()
          start = nil
          last = nil
        }
        let x = left + (right - left) * min(1, (s.date - now + span) / span)
        let pt = CGPoint(x: x, y: top + height * (100 - s.cpu) / (100 - floorValue))
        if let p = last {
          let m = (p.x + x) / 2
          curve.addCurve(to: pt, control1: CGPoint(x: m, y: p.y), control2: CGPoint(x: m, y: pt.y))
        } else {
          start = pt
          curve.move(to: pt)
        }
        last = pt
        previous = s.date
      }
      finish(&context)
      if let pt = last {
        for (r, color) in [(5.5, Theme.accent.opacity(0.2)), (2.75, Theme.accent)] {
          context.fill(
            Path(ellipseIn: .init(x: pt.x - r, y: pt.y - r, width: r * 2, height: r * 2)),
            with: .color(color))
        }
      }
    }.accessibilityLabel("CPU usage for the last \(minutes) minutes")
  }
}

struct Stat: View {
  let label: String
  let value: Double
  let unit: String
  var body: some View {
    VStack(alignment: .leading, spacing: 3) {
      Text(label).font(Scale.caption).foregroundStyle(.secondary).lineLimit(1)
      HStack(alignment: .firstTextBaseline, spacing: 3) {
        Text(String(format: "%.1f", value)).font(Scale.title.monospacedDigit())
        Text(unit).font(Scale.caption).foregroundStyle(.secondary)
      }.lineLimit(1).minimumScaleFactor(0.8)
    }
    .padding(.horizontal, 12)
    .frame(maxWidth: .infinity, alignment: .leading)
  }
}

struct Breakdown: View {
  struct Share: Identifiable {
    let id: String
    let percent: Int
    let color: Color
  }
  let snap: Snapshot
  private var parts: [Share] {
    var parts = [
      Share(id: "Jobs", percent: snap.jobPercent, color: Theme.accent),
      Share(id: "Other", percent: snap.otherPercent, color: .primary.opacity(0.55)),
    ]
    if snap.systemCPU != nil {
      parts += [
        Share(id: "System", percent: snap.systemPercent, color: .primary.opacity(0.34)),
        Share(id: "Unassigned", percent: snap.unassignedPercent, color: .primary.opacity(0.17)),
      ]
    }
    return parts
  }

  var body: some View {
    VStack(spacing: 8) {
      GeometryReader { geometry in
        HStack(spacing: 1) {
          ForEach(parts.filter { $0.percent > 0 }) { part in
            Rectangle().fill(part.color)
              .frame(width: max(1, geometry.size.width * Double(part.percent) / 100 - 1))
          }
        }
        .frame(maxWidth: .infinity, alignment: .leading)
        .background(Color.primary.opacity(0.06))
        .clipShape(Capsule())
      }.frame(height: 4).accessibilityHidden(true)
      HStack(spacing: 0) {
        ForEach(Array(parts.enumerated()), id: \.offset) { index, part in
          if index > 0 { Spacer(minLength: 6) }
          HStack(spacing: 5) {
            RoundedRectangle(cornerRadius: 1.5).fill(part.color).frame(width: 7, height: 7)
            Text(part.id).foregroundStyle(.secondary)
            Text("\(part.percent)%").monospacedDigit()
          }
        }
      }
      .font(Scale.caption.weight(.medium)).lineLimit(1).minimumScaleFactor(0.84)
    }
    .help(snap.systemCPU == nil
      ? "Estimated shares of total CPU. Other includes system and unassigned work."
      : "Jobs and Other show user time across this account. System is kernel time. Unassigned includes other accounts and missed samples. Process rows include system calls.")
  }
}

struct Activity: View {
  @ObservedObject var model: Dashboard
  var snap: Snapshot { model.current }
  var body: some View {
    VStack(spacing: 0) {
      HStack(alignment: .top) {
        VStack(alignment: .leading, spacing: 0) {
          Text("Mac CPU").font(Scale.caption.weight(.medium)).foregroundStyle(.secondary)
          HStack(alignment: .firstTextBaseline, spacing: 2) {
            Text(String(format: "%.0f", snap.cpu)).font(Scale.display).tracking(-0.6)
            Text("%").font(Scale.title.weight(.regular)).foregroundStyle(.secondary)
            if !model.samples.isEmpty {
              let avg = model.samples.reduce(0) { $0 + $1.cpu } / Double(model.samples.count)
              Text(String(format: "%.0f%% avg", avg)).font(Scale.caption).monospacedDigit()
                .foregroundStyle(.secondary).padding(.leading, 8)
            }
          }
        }
        Spacer()
        RangeSwitch(model: model).padding(.top, 2)
      }
      Group {
        if model.samples.isEmpty {
          Text("Waiting for history").font(Scale.callout).foregroundStyle(.secondary)
        } else {
          Trace(points: model.samples, minutes: model.window)
        }
      }
      .frame(height: 92).padding(.top, 6)
      Breakdown(snap: snap).padding(.top, 10)
      HStack(spacing: 0) {
        Stat(label: "Job budget", value: snap.budget, unit: "GiB")
          .help(String(format: "Jobs charged %.1f GiB including browser helpers and reservations. %.0f GiB physical RAM.", snap.charged, snap.ram))
        divider
        Stat(label: "Swap I/O", value: snap.swap, unit: "MiB/s")
          .help(String(format: "%.1f GiB of swap in use", snap.swapUsed))
        divider
        Stat(label: "Wake delay", value: snap.lag, unit: "ms")
          .help("Scheduling delay. \(snap.cores) cores, load \(snap.load)")
      }
      .padding(.vertical, 10).modifier(Surface()).padding(.top, 14)
    }
  }

  private var divider: some View {
    Rectangle().fill(Color.primary.opacity(0.09)).frame(width: 0.5, height: 30)
  }
}

struct WorkerRow: View {
  let w: Worker
  @State private var hover = false
  var symbol: String {
    if w.kind == "waiting" { return "pause" }
    if w.tree { return "globe" }
    if w.kind == "other" { return "cpu" }
    return "terminal"
  }
  var subtitle: String {
    if !w.detail.isEmpty { return w.detail }
    let prefix = "PID \(w.id)"
    switch w.kind {
    case "priority": return prefix + " · Low priority"
    case "accounted", "observing": return prefix + " · Observed"
    case "other": return prefix
    default: return prefix + " · Managed"
    }
  }
  var tip: String {
    "\(w.name) · PID \(w.id) · \(w.tree ? "Observed browser tree · " : "")\(subtitle)"
  }
  var body: some View {
    HStack(spacing: 10) {
      Image(systemName: symbol).font(.system(size: 11, weight: .medium))
        .foregroundStyle(.secondary).frame(width: 24, height: 24)
        .background(Color.primary.opacity(0.06), in: RoundedRectangle(cornerRadius: 6, style: .continuous))
      VStack(alignment: .leading, spacing: 1) {
        Text(w.name).font(Scale.body.weight(.medium)).lineLimit(1).truncationMode(.middle)
        Text(subtitle).font(Scale.caption).foregroundStyle(.secondary).lineLimit(1)
          .minimumScaleFactor(0.85)
      }
      Spacer(minLength: 8)
      Group {
        if w.kind != "waiting" {
          Text(w.cores < 0.005 ? "Idle" : String(format: "%.2f cores", w.cores))
        } else {
          Text(verbatim: "PID \(w.id)")
        }
      }
      .font(Scale.callout).monospacedDigit().foregroundStyle(.secondary).lineLimit(1)
      Text(w.footprint).font(Scale.callout.weight(.medium)).monospacedDigit()
        .frame(width: 60, alignment: .trailing)
    }
    .frame(height: 40).padding(.horizontal, 6)
    .background(.primary.opacity(hover ? 0.05 : 0), in: RoundedRectangle(cornerRadius: 7, style: .continuous))
    .contentShape(Rectangle()).onHover { hover = $0 }
    .contextMenu {
      Button("Copy PID") {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(String(w.id), forType: .string)
      }
    }.help(tip)
  }
}

struct Workers: View {
  @ObservedObject var model: Dashboard
  var snap: Snapshot { model.current }
  var groups: [[Worker]] {
    [snap.jobs, snap.waiting, snap.others]
  }
  var body: some View {
    VStack(spacing: 4) {
      HStack(spacing: 16) {
        ForEach(0..<3, id: \.self) { k in
          let active = model.tab == k
          Button {
            model.tab = k
          } label: {
            HStack(spacing: 5) {
              Text(["Jobs", "Waiting", "Other"][k]).font(Scale.callout.weight(active ? .semibold : .medium))
              Text("\(groups[k].count)").font(Scale.micro.weight(.semibold)).monospacedDigit()
                .padding(.horizontal, 5).frame(minWidth: 18, minHeight: 16)
                .background(Color.primary.opacity(active ? 0.1 : 0.06), in: Capsule())
            }
            .foregroundStyle(active ? .primary : .secondary)
            .padding(.bottom, 9)
            .overlay(alignment: .bottom) {
              if active { Rectangle().fill(Theme.accent).frame(height: 1.5) }
            }
            .contentShape(Rectangle())
          }.buttonStyle(.plain).accessibilityAddTraits(active ? .isSelected : [])
        }
        Spacer(minLength: 6)
        if let count = snap.completedPerMinute {
          HStack(spacing: 4) {
            Image(systemName: "checkmark.circle")
            ViewThatFits(in: .horizontal) {
              Text("\(count) jobs/min").fixedSize()
              Text("\(count)/min")
            }
          }
          .font(Scale.caption.weight(.medium)).monospacedDigit()
          .foregroundStyle(.secondary).lineLimit(1).padding(.bottom, 9)
          .accessibilityElement(children: .ignore)
          .accessibilityLabel("\(count) managed jobs finished in the last minute")
          .help("Managed workers that exited in the last 60 seconds, including failures. Resets when the controller restarts.")
        }
      }.lineLimit(1).overlay(alignment: .bottom) { Hairline() }
      if groups[model.tab].isEmpty {
        VStack(spacing: 5) {
          Image(systemName: model.tab == 1 ? "checkmark.circle" : "moon.zzz")
            .font(.system(size: 18, weight: .light)).foregroundStyle(.tertiary)
            .padding(.bottom, 3)
          Text(["No active jobs", "Queue is clear", "No other busy apps"][model.tab])
            .font(Scale.body.weight(.medium))
          Text(
            [
              "See Other for CPU used outside DevQ.", "No jobs are waiting for capacity.",
              "System services can still use CPU.",
            ][model.tab]
          )
          .font(Scale.caption).foregroundStyle(.secondary)
        }.frame(maxWidth: .infinity, maxHeight: .infinity)
      } else {
        ScrollView {
          LazyVStack(spacing: 0) {
            ForEach(groups[model.tab]) { w in WorkerRow(w: w) }
          }
        }.padding(.horizontal, -6).id(model.tab)
      }
    }
  }
}

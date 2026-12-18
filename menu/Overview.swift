import AppKit
import SwiftUI

let iris = Color(
  nsColor: NSColor(name: nil) { appearance in
    appearance.bestMatch(from: [.darkAqua, .aqua]) == .darkAqua
      ? NSColor(srgbRed: 0.69, green: 0.59, blue: 1, alpha: 1)
      : NSColor(srgbRed: 0.39, green: 0.24, blue: 0.87, alpha: 1)
  })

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

let mint = Color(red: 0.28, green: 0.85, blue: 0.72)
let sky = Color(red: 0.34, green: 0.69, blue: 1)
let peach = Color(red: 1, green: 0.66, blue: 0.36)
let accent = LinearGradient(
  colors: [Color(red: 0.55, green: 0.37, blue: 1), Color(red: 0.36, green: 0.32, blue: 0.97)],
  startPoint: .topLeading, endPoint: .bottomTrailing)

struct GlassCard: ViewModifier {
  @Environment(\.colorScheme) var appearance
  var dark: Bool { appearance == .dark }
  func body(content: Content) -> some View {
    let card = RoundedRectangle(cornerRadius: 18, style: .continuous)
    content.background {
      card.fill(
        LinearGradient(
          colors: [.white.opacity(dark ? 0.084 : 0.75), .white.opacity(dark ? 0.037 : 0.41)],
          startPoint: .topLeading, endPoint: .bottomTrailing)
      )
      .overlay(
        card.strokeBorder(
          LinearGradient(
            colors: [.white.opacity(dark ? 0.17 : 0.98), .primary.opacity(0.06)],
            startPoint: .topLeading, endPoint: .bottomTrailing), lineWidth: 0.8))
    }
  }
}

struct RangeSwitch: View {
  @ObservedObject var model: Dashboard
  @Environment(\.colorScheme) var scheme
  var body: some View {
    HStack(spacing: 1) {
      ForEach([5, 15, 60], id: \.self) { span in
        let selected = span == model.window
        Button {
          model.window = span
          model.refresh(true)
        } label: {
          Text(span == 60 ? "1h" : "\(span)m")
            .font(.system(size: 11.5, weight: selected ? .semibold : .medium))
            .foregroundStyle(selected ? .primary : .secondary)
            .frame(width: 38, height: 23)
            .background {
              if selected {
                Capsule().fill(.white.opacity(scheme == .dark ? 0.16 : 0.92)).shadow(
                  color: .black.opacity(0.08), radius: 2, y: 1)
              }
            }.contentShape(Capsule())
        }.buttonStyle(.plain).accessibilityLabel("Last \(span) minutes")
          .accessibilityAddTraits(selected ? .isSelected : [])
      }
    }.padding(3).background(.primary.opacity(0.06), in: Capsule())
  }
}

struct Trace: View {
  let points: [Sample]
  let minutes: Int
  @Environment(\.colorScheme) var scheme

  var body: some View {
    let now = Date().timeIntervalSince1970
    let floorValue = max(0, min(80, floor(((points.map(\.cpu).min() ?? 0) - 6) / 20) * 20))
    let tone = scheme == .dark ? mint : Color(red: 0.0, green: 0.66, blue: 0.64)
    Canvas { context, size in
      let left = 28.0
      let right = size.width - 7
      let height = size.height - 17
      let span = Double(minutes * 60)
      for fraction in [0.0, 0.5, 1.0] {
        let y = 8 + height * fraction
        let value = Int(100 - (100 - floorValue) * fraction)
        let text = Text("\(value)").font(.system(size: 10, weight: .medium, design: .rounded))
          .foregroundColor(.secondary.opacity(0.85))
        context.draw(text, at: CGPoint(x: 0, y: y), anchor: .leading)
        var path = Path()
        path.move(to: .init(x: left, y: y))
        path.addLine(to: .init(x: right, y: y))
        context.stroke(
          path, with: .color(.secondary.opacity(0.26)),
          style: .init(lineWidth: 0.65, dash: [2.5, 4]))
      }
      let color = GraphicsContext.Shading.linearGradient(
        Gradient(colors: [iris, sky, tone]), startPoint: .zero, endPoint: CGPoint(x: right, y: 0))
      var curve = Path()
      var start: CGPoint?
      var last: CGPoint?
      var previous = 0.0
      func finish(_ c: inout GraphicsContext) {
        guard let p = start, let end = last else { return }
        var area = curve
        area.addLine(to: .init(x: end.x, y: size.height))
        area.addLine(to: .init(x: p.x, y: size.height))
        area.closeSubpath()
        c.drawLayer { layer in
          layer.fill(area, with: color)
          layer.blendMode = .destinationIn
          layer.fill(
            Path(CGRect(origin: .zero, size: size)),
            with: .linearGradient(
              Gradient(colors: [.black.opacity(0.4), .black.opacity(0.0)]), startPoint: .zero,
              endPoint: CGPoint(x: 0, y: size.height)))
        }
        c.drawLayer { layer in
          layer.addFilter(.blur(radius: 4))
          layer.opacity = 0.45
          layer.stroke(curve, with: color, lineWidth: 3)
        }
        c.stroke(
          curve, with: color, style: .init(lineWidth: 2.2, lineCap: .round, lineJoin: .round))
      }
      for s in points where s.date >= now - span && s.date <= now + 1 {
        if s.date - previous > 12 {
          finish(&context)
          curve = Path()
          start = nil
          last = nil
        }
        let x = left + (right - left) * min(1, (s.date - now + span) / span)
        let pt = CGPoint(x: x, y: 8 + height * (100 - s.cpu) / (100 - floorValue))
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
        for (r, clr) in [(6.8, tone.opacity(0.23)), (3.6, tone), (1.6, Color.white)] {
          context.fill(
            Path(ellipseIn: .init(x: pt.x - r, y: pt.y - r, width: r * 2, height: r * 2)),
            with: .color(clr))
        }
      }
    }.accessibilityLabel("CPU usage for the last \(minutes) minutes")
  }
}

struct Stat: View {
  let symbol: String
  let color: Color
  let label: String
  let value: Double
  let unit: String
  @Environment(\.colorScheme) var scheme
  var body: some View {
    VStack(alignment: .leading, spacing: 4) {
      HStack(spacing: 5) {
        Image(systemName: symbol).font(.system(size: 11, weight: .semibold)).foregroundStyle(color)
          .brightness(scheme == .dark ? 0 : -0.16)
        Text(label).font(.system(size: 11.5, weight: .medium)).foregroundStyle(.secondary)
      }.lineLimit(1)
      HStack(alignment: .firstTextBaseline, spacing: 3) {
        Text(String(format: "%.1f", value)).font(
          .system(size: 18, weight: .semibold, design: .rounded)
        ).monospacedDigit()
        Text(unit).font(.system(size: 11, weight: .medium)).foregroundStyle(.secondary)
      }.lineLimit(1).minimumScaleFactor(0.8)
    }.frame(maxWidth: .infinity, alignment: .leading)
  }
}

struct Activity: View {
  private func share(_ title: String, _ percent: Int, _ color: Color) -> some View {
    HStack(spacing: 4) {
      Circle().fill(color).frame(width: 6, height: 6)
      Text("\(title) \(percent)%").font(.system(size: 11, weight: .medium))
        .monospacedDigit().foregroundStyle(.secondary).lineLimit(1).minimumScaleFactor(0.84)
    }
  }

  @ObservedObject var model: Dashboard
  var snap: Snapshot { model.current }
  var body: some View {
    VStack(spacing: 0) {
      HStack(alignment: .center) {
        VStack(alignment: .leading, spacing: 0) {
          Text("Mac CPU").font(.system(size: 13, weight: .medium)).foregroundStyle(.secondary)
          HStack(alignment: .firstTextBaseline, spacing: 2) {
            Text(String(format: "%.0f", snap.cpu))
              .font(.system(size: 46, weight: .medium, design: .rounded)).monospacedDigit()
              .tracking(-1.5)
            Text("%").font(.system(size: 26, weight: .medium, design: .rounded)).foregroundStyle(
              .secondary)
            if !model.samples.isEmpty {
              let avg = model.samples.reduce(0) { $0 + $1.cpu } / Double(model.samples.count)
              Text(String(format: "%.0f%% avg", avg)).font(.system(size: 12, weight: .medium))
                .foregroundStyle(.secondary).padding(.leading, 8)
            }
          }
        }
        Spacer()
        RangeSwitch(model: model)
      }
      if model.samples.isEmpty {
        Text("Waiting for history").foregroundStyle(.secondary).frame(height: 94)
      } else {
        Trace(points: model.samples, minutes: model.window).frame(height: 94)
      }
      HStack(spacing: 0) {
        share("Jobs", snap.jobPercent, iris)
        Spacer(minLength: 4)
        share("Other", snap.otherPercent, sky)
        if snap.systemCPU != nil {
          Spacer(minLength: 4)
          share("System", snap.systemPercent, mint)
          Spacer(minLength: 4)
          share("Unassigned", snap.unassignedPercent, peach)
        }
      }
      .padding(.top, 6)
      .help(snap.systemCPU == nil
        ? "Estimated shares of total CPU. Other includes system and unassigned work."
        : "Jobs and Other show user time across this account. System is kernel time. Unassigned includes other accounts and missed samples. Process rows include system calls.")
      HStack(spacing: 13) {
        Stat(
          symbol: "memorychip", color: iris, label: "Job budget", value: snap.budget, unit: "GiB"
        )
        .help(String(format: "Jobs charged %.1f GiB including browser helpers and reservations. %.0f GiB physical RAM.", snap.charged, snap.ram))
        Divider().frame(height: 28)
        Stat(
          symbol: "arrow.up.arrow.down", color: sky, label: "Swap I/O", value: snap.swap,
          unit: "MiB/s"
        )
        .help(String(format: "%.1f GiB of swap in use", snap.swapUsed))
        Divider().frame(height: 28)
        Stat(
          symbol: "waveform.path.ecg", color: peach, label: "Wake delay", value: snap.lag,
          unit: "ms"
        )
        .help("Scheduling delay. \(snap.cores) cores, load \(snap.load)")
      }.padding(.horizontal, 14).padding(.vertical, 12).modifier(GlassCard()).padding(.top, 13)
    }
  }
}

struct WorkerRow: View {
  let w: Worker
  @State private var hover = false
  var style: (String, Color) {
    if w.kind == "waiting" { return ("pause.fill", peach) }
    if w.tree { return ("globe", iris) }
    if w.kind == "other" { return ("cpu", sky) }
    let icons = [
      ("terminal", iris), ("chevron.left.forwardslash.chevron.right", mint), ("shippingbox", peach),
      ("gearshape.2", sky),
    ]
    let code = w.name.utf8.reduce(0) { ($0 * 31 + Int($1)) % 997 }
    return icons[(code + w.name.utf8.count) % icons.count]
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
  var body: some View {
    HStack(spacing: 10) {
      Image(systemName: style.0).font(.system(size: 13.5, weight: .medium))
        .foregroundStyle(style.1).frame(width: 29, height: 29)
        .background(
          style.1.opacity(0.115), in: RoundedRectangle(cornerRadius: 9, style: .continuous))
      VStack(alignment: .leading, spacing: 2) {
        Text(w.name).font(.system(size: 13, weight: .medium)).lineLimit(1).truncationMode(.middle)
        Text(subtitle)
          .font(.system(size: 11)).foregroundStyle(.secondary).lineLimit(1)
          .minimumScaleFactor(0.82)
      }
      Spacer(minLength: 3)
      if w.kind != "waiting" {
        Text(w.cores < 0.005 ? "Idle" : String(format: "%.2f cores", w.cores)).foregroundStyle(
          .secondary
        )
        .font(.system(size: 12)).monospacedDigit()
      } else {
        Text("PID \(w.id)").font(.caption).foregroundStyle(.secondary)
      }
      Text(w.footprint).font(.system(size: 12, weight: .medium)).monospacedDigit().frame(
        width: 61, alignment: .trailing)
    }.frame(height: 43).padding(.horizontal, 6).background(
      .primary.opacity(hover ? 0.05 : 0), in: RoundedRectangle(cornerRadius: 10)
    )
    .contentShape(Rectangle()).onHover { hover = $0 }
    .contextMenu {
      Button("Copy PID") {
        NSPasteboard.general.clearContents()
        NSPasteboard.general.setString(String(w.id), forType: .string)
      }
    }.help("\(w.name) · PID \(w.id) · \(w.tree ? "Observed browser tree · " : "")\(subtitle)")
  }
}

struct Workers: View {
  @ObservedObject var model: Dashboard
  @Environment(\.colorScheme) private var scheme
  var snap: Snapshot { model.current }
  var groups: [[Worker]] {
    [snap.jobs, snap.waiting, snap.others]
  }
  var body: some View {
    VStack(spacing: 6) {
      HStack(spacing: 0) {
        ForEach(0..<3, id: \.self) { k in
          let active = model.tab == k
          Button {
            model.tab = k
          } label: {
            HStack(spacing: 6) {
              Text(["Jobs", "Waiting", "Other"][k]).font(
                .system(size: 12.5, weight: active ? .semibold : .medium))
              Text("\(groups[k].count)").font(
                .system(size: 10.5, weight: .semibold, design: .rounded)
              )
              .padding(.horizontal, 5).padding(.vertical, 2)
              .foregroundStyle(active ? iris : Color.secondary)
              .background(
                (active ? iris : Color.primary).opacity(active ? 0.18 : 0.06), in: Capsule())
            }.padding(.bottom, 10).foregroundStyle(active ? .primary : .secondary)
              .overlay(alignment: .bottom) { if active { Capsule().fill(iris).frame(height: 2) } }
              .contentShape(Rectangle())
          }.buttonStyle(.plain).accessibilityAddTraits(active ? .isSelected : [])
          if k < 2 { Spacer() }
        }
        if let count = snap.completedPerMinute {
          Spacer(minLength: 6)
          HStack(spacing: 4) {
            Image(systemName: "checkmark.circle.fill")
              .foregroundStyle(scheme == .dark ? mint : Color(red: 0.05, green: 0.52, blue: 0.40))
            ViewThatFits(in: .horizontal) {
              Text("\(count) jobs/min").fixedSize()
              Text("\(count)/min")
            }
          }
          .font(.system(size: 11.5, weight: .medium)).monospacedDigit()
          .foregroundStyle(.secondary).lineLimit(1).padding(.bottom, 10)
          .accessibilityElement(children: .ignore)
          .accessibilityLabel("\(count) managed jobs finished in the last minute")
          .help("Managed workers that exited in the last 60 seconds, including failures. Resets when the controller restarts.")
        }
      }.lineLimit(1).overlay(alignment: .bottom) { Divider().opacity(0.55) }
      if groups[model.tab].isEmpty {
        VStack(spacing: 7) {
          Image(systemName: model.tab == 1 ? "checkmark.circle" : "moon.zzz")
            .font(.system(size: 23, weight: .light)).foregroundStyle(.secondary)
          Text(["No active jobs", "Queue is clear", "No other busy apps"][model.tab])
            .font(.system(size: 13, weight: .medium))
          Text(
            [
              "See Other for CPU used outside DevQ.", "No jobs are waiting for capacity.",
              "System services can still use CPU.",
            ][model.tab]
          )
          .font(.caption).foregroundStyle(.secondary)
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

import AppKit
import SwiftUI

struct DragSurface: NSViewRepresentable {
  final class Handle: NSView {
    override var mouseDownCanMoveWindow: Bool { false }
    override func mouseDown(with event: NSEvent) {
      window?.performDrag(with: event)
    }
    override func acceptsFirstMouse(for event: NSEvent?) -> Bool { true }
    override func resetCursorRects() {
      addCursorRect(bounds, cursor: .openHand)
    }
  }

  func makeNSView(context: Context) -> Handle { Handle() }
  func updateNSView(_ view: Handle, context: Context) {}
}

private struct Grip: View {
  @Environment(\.accessibilityReduceMotion) private var reduceMotion
  @State private var hovering = false
  let floating: Bool

  var body: some View {
    Capsule()
      .fill(.primary.opacity(hovering ? 0.32 : 0.16))
      .frame(width: hovering ? 40 : 34, height: 4)
      .animation(reduceMotion ? nil : .easeOut(duration: 0.15), value: hovering)
      .frame(maxWidth: .infinity).frame(height: floating ? 17 + PanelPlacement.extraHeight : 17)
      .overlay { DragSurface() }
      .onHover { hovering = $0 }
      .help(floating ? "Drag to move DevQ" : "Drag out to keep DevQ floating")
  }
}

struct ScreenHeader<Trailing: View>: View {
  let title: String
  let backHelp: String
  var cancels = false
  let back: () -> Void
  @ViewBuilder var trailing: () -> Trailing

  var body: some View {
    HStack(spacing: 6) {
      Button(action: back) {
        Image(systemName: "chevron.left")
      }
      .buttonStyle(IconButton()).help(backHelp).accessibilityLabel("Back")
      .keyboardShortcut(cancels ? .cancelAction : nil)
      HStack {
        Text(title).font(Scale.title)
        Spacer()
      }.frame(height: 28).overlay { DragSurface() }
      trailing()
    }.frame(height: 28).padding(.leading, -4)
  }
}

struct Tuning: View {
  @ObservedObject var model: Dashboard
  let policy: Policy

  private var changed: Bool {
    model.manual != policy.manual || (model.manual && model.draft != policy.value.numbers)
  }
  private var valid: Bool {
    var limits = policy.value
    limits.numbers = model.draft
    return !model.manual || (limits.valid && model.draft[4] < model.current.ram * 1024)
  }
  private func field(_ index: Int) -> some View {
    let text = Binding<String>(
      get: {
        model.manual ? model.fields[index] : String(format: "%g", policy.automatic.numbers[index])
      },
      set: { new in
        model.fields[index] = new
        model.draft[index] = Double(new.replacingOccurrences(of: ",", with: ".")) ?? .nan
      })
    return TextField("", text: text)
      .textFieldStyle(.plain).multilineTextAlignment(.trailing).font(Scale.body.monospacedDigit())
      .foregroundStyle(model.manual ? .primary : .secondary)
      .padding(.horizontal, 8).frame(width: 64, height: 24)
      .modifier(FieldChrome())
      .disabled(!model.manual)
      .accessibilityLabel(["Load pacing", "Load hold", "Swap pacing", "Swap hold"][index])
  }
  private func pair(_ label: Text, _ index: Int) -> some View {
    HStack(spacing: 8) {
      label.font(Scale.body)
      Spacer()
      field(index)
      field(index + 1)
    }
  }
  private func adjustment(
    _ name: String, _ index: Int, _ range: ClosedRange<Double>, _ step: Double,
    _ scale: Double, _ unit: String
  ) -> some View {
    let value = Binding<Double>(
      get: { (model.manual ? model.draft[index] : policy.automatic.numbers[index]) / scale },
      set: { model.draft[index] = (($0 / step).rounded() * step * scale * 100).rounded() / 100 })
    return VStack(spacing: 4) {
      HStack {
        Text(name).font(Scale.body)
        Spacer()
        Text(String(format: "%.1f %@", value.wrappedValue, unit))
          .font(Scale.body.weight(.medium)).monospacedDigit()
          .foregroundStyle(model.manual ? .primary : .secondary)
      }
      Track(value: value, range: range, step: step, title: name)
        .disabled(!model.manual).opacity(model.manual ? 1 : 0.5)
      Text(
        index == 4
          ? "Keep this memory outside the job budget."
          : "Slow new starts when scheduling delays reach this level."
      )
      .font(Scale.caption).foregroundStyle(.secondary)
      .frame(maxWidth: .infinity, alignment: .leading)
    }
  }

  var body: some View {
    VStack(spacing: 12) {
      ScreenHeader(title: "Tuning", backHelp: "Back without saving", cancels: true) {
        model.editing = false
      } trailing: {
        Button("Apply") { model.apply() }
          .buttonStyle(PrimaryButton()).keyboardShortcut(.defaultAction)
          .disabled(!valid || !changed || !model.current.online)
      }
      Segmented(
        options: [false, true], selection: model.manual,
        describe: { $0 ? "Manual" : "Automatic" },
        select: { model.manual = $0 }
      ) { option, _ in
        HStack(spacing: 6) {
          Image(systemName: option ? "slider.horizontal.3" : "waveform.path.ecg")
            .font(.system(size: 11, weight: .medium))
          Text(option ? "Manual" : "Automatic")
        }.font(Scale.callout.weight(.medium))
      }
      .frame(height: 28)
      Text(
        model.manual
          ? "DevQ still adapts to load. Your thresholds stay fixed until you switch back to Automatic."
          : "DevQ adjusts how many jobs can run using live measurements and learned job sizes."
      )
      .font(Scale.callout).foregroundStyle(.secondary).frame(
        maxWidth: .infinity, alignment: .leading
      )
      .fixedSize(horizontal: false, vertical: true)
      VStack(spacing: 10) {
        HStack(spacing: 8) {
          Text("Thresholds").font(Scale.callout.weight(.semibold)).foregroundStyle(.primary)
          Spacer()
          Text("Pace").frame(width: 64, alignment: .trailing)
          Text("Hold").frame(width: 64, alignment: .trailing)
        }.font(Scale.caption).foregroundStyle(.secondary)
        pair(Text("Load average"), 0)
        pair(Text("Swap ") + Text("MiB/s").foregroundColor(.secondary), 2)
        Hairline()
        Text(
          "The first limit spaces out new jobs. The second holds them in the queue until pressure eases."
        )
        .font(Scale.caption).foregroundStyle(.secondary).fixedSize(
          horizontal: false, vertical: true
        )
        .frame(maxWidth: .infinity, alignment: .leading)
      }.padding(12).modifier(Surface())
      VStack(spacing: 10) {
        adjustment(
          "Memory reserve", 4, 0...max(1, model.current.ram * 0.75), 0.1, 1024, "GiB")
        Hairline()
        adjustment(
          "Wake delay", 5, 0.5...max(20, policy.automatic.numbers[5]), 0.1, 1, "ms")
      }.padding(12).modifier(Surface())
      Spacer(minLength: 0)
      Group {
        if let error = model.message {
          Text(error).foregroundStyle(Theme.critical).lineLimit(2)
        } else if !valid {
          Text("Use positive values with Pace below Hold.").foregroundStyle(Theme.caution)
        } else if model.applying {
          ProgressView().controlSize(.small)
        } else {
          HStack {
            Text(
              model.manual ? "Thermal protection stays on." : "Adaptive scheduling is enabled."
            )
            .foregroundStyle(.secondary)
            Spacer()
            if model.manual {
              Button("Reset") {
                model.draft = policy.automatic.numbers
                model.fields = model.draft.prefix(4).map { String(format: "%g", $0) }
              }.buttonStyle(.plain).foregroundStyle(Theme.accent)
            }
          }
        }
      }
      .font(Scale.caption).frame(maxWidth: .infinity, alignment: .leading)
    }.disabled(model.applying)
  }
}

struct PopoverView: View {
  @ObservedObject var model: Dashboard
  @Environment(\.colorScheme) var scheme
  var snap: Snapshot { model.current }
  var dark: Bool { scheme == .dark }
  var statusColor: Color {
    if snap.thermal == "critical" { return Theme.critical }
    return snap.gate == "open" && snap.waiting.isEmpty ? Theme.positive : Theme.caution
  }
  var pressureColor: Color {
    snap.pressure >= 4 ? Theme.critical : snap.pressure >= 2 ? Theme.caution : Theme.positive
  }

  var header: some View {
    HStack(spacing: 8) {
      HStack(spacing: 7) {
        Image(nsImage: Art.status).renderingMode(.template).resizable().interpolation(.high)
          .frame(width: 17, height: 17).foregroundStyle(.primary)
        Text("DevQ").font(Scale.title).tracking(-0.2)
        Spacer()
        if snap.online {
          HStack(spacing: 6) {
            Circle().fill(statusColor).frame(width: 6, height: 6)
            Text(snap.gateTitle).font(Scale.caption.weight(.medium))
          }
          .padding(.horizontal, 9).frame(height: 22)
          .background(Color.primary.opacity(0.06), in: Capsule())
          .overlay(Capsule().strokeBorder(Color.primary.opacity(0.06), lineWidth: 0.5))
        }
      }.overlay { DragSurface() }
      Menu {
        if snap.online {
          Text(
            "\(snap.cores) cores · \(Int(snap.ram)) GB RAM · Load \(String(format:"%.1f",snap.load))"
          )
          Text("Thermal state · \(snap.thermal.capitalized)")
          Text("\(snap.learned) local patterns")
          Divider()
        }
        Button("Jev roles…") { model.configuringJev = true }
        Divider()
        Button("Open DevQ folder") { NSWorkspace.shared.open(Local.directory) }
        Button("Open guide") {
          NSWorkspace.shared.open(Local.home.appendingPathComponent(".local/share/devq/README.md"))
        }
        Divider()
        Button("Quit DevQ menu") { model.quit() }.keyboardShortcut("q")
      } label: {
        Image(systemName: "ellipsis").font(.system(size: 13, weight: .semibold)).frame(
          width: 24, height: 24)
      }.menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize().help("More options")
    }.frame(height: 28)
  }
  var overview: some View {
    VStack(spacing: 0) {
      header.padding(.bottom, 14)
      if snap.online {
        Activity(model: model).padding(.bottom, 14)
        Workers(model: model).frame(maxHeight: .infinity).padding(.bottom, 8)
        Hairline()
        HStack(spacing: 7) {
          Circle().fill(pressureColor).frame(width: 6, height: 6)
          Text(
            snap.pressure >= 4
              ? "Critical memory pressure" : snap.pressure >= 2 ? "Elevated memory pressure" : "Normal memory pressure"
          )
          .font(Scale.caption.weight(.medium)).foregroundStyle(.secondary)
          Spacer()
          Button {
            model.edit()
          } label: {
            HStack(spacing: 6) {
              Image(systemName: "slider.horizontal.3").font(.system(size: 11, weight: .medium))
                .foregroundStyle(.secondary)
              Text(model.policy?.manual == true ? "Manual" : "Automatic")
              Image(systemName: "chevron.right").font(.system(size: 9, weight: .semibold))
                .foregroundStyle(.tertiary)
            }
          }.buttonStyle(QuietButton()).disabled(model.policy == nil).help("Tune admission thresholds")
            .accessibilityLabel("Tune thresholds")
        }.padding(.top, 10)
      } else {
        Spacer()
        Image(systemName: "waveform.slash").font(.system(size: 26, weight: .light))
          .foregroundStyle(.tertiary)
        Text("Controller unavailable").font(Scale.body.weight(.semibold)).padding(.top, 12)
          .padding(.bottom, 6)
        Text(
          "DevQ is off or data is stale. Check devq status in Terminal. The panel reconnects automatically."
        )
        .font(Scale.callout).foregroundStyle(.secondary).multilineTextAlignment(.center).padding(
          .horizontal, 28)
        Spacer()
      }
    }
  }
  var body: some View {
    Group {
      if model.configuringJev {
        JevSettings(controller: model.jev, snapshot: model.current) { model.configuringJev = false }
      } else if model.editing, let policy = model.policy {
        Tuning(model: model, policy: policy)
      } else {
        overview
      }
    }.padding(.horizontal, Theme.inset).padding(.top, 17).padding(.bottom, 14)
      .frame(width: PanelPlacement.size.width, height: PanelPlacement.size.height, alignment: .top)
      .padding(.top, model.floating ? PanelPlacement.extraHeight : 0)
      .overlay(alignment: .top) { Grip(floating: model.floating) }
      .overlay(alignment: .topLeading) {
        if model.floating {
          Button(action: model.close) {
            Image(systemName: "xmark.circle.fill")
              .font(.system(size: 13, weight: .medium))
              .foregroundStyle(.tertiary)
              .frame(width: 24, height: 24).contentShape(Circle())
          }.buttonStyle(.plain).help("Close widget").accessibilityLabel("Close widget")
            .keyboardShortcut("w").padding(.leading, 7).padding(.top, 6).transition(.opacity)
        }
      }
      .background {
        ZStack {
          Rectangle().fill(.ultraThinMaterial)
          (dark
            ? Color(red: 0.11, green: 0.11, blue: 0.12)
            : Color(red: 0.965, green: 0.965, blue: 0.97)).opacity(dark ? 0.84 : 0.8)
        }
      }
      .clipShape(RoundedRectangle(cornerRadius: 16, style: .continuous))
      .overlay {
        RoundedRectangle(cornerRadius: 16, style: .continuous)
          .strokeBorder(Color.primary.opacity(dark ? 0.16 : 0.1), lineWidth: 0.5).allowsHitTesting(false)
      }
      .frame(maxHeight: .infinity, alignment: .top)
  }
}

struct Track: View {
  @Binding var value: Double
  let range: ClosedRange<Double>
  let step: Double
  let title: String
  @FocusState var focus: Bool
  private let knob = 16.0
  private func set(_ x: Double) { value = min(range.upperBound, max(range.lowerBound, x)) }
  var body: some View {
    GeometryReader { geometry in
      let width = max(1, geometry.size.width - knob)
      let fraction = max(
        0, min(1, (value - range.lowerBound) / (range.upperBound - range.lowerBound)))
      ZStack(alignment: .leading) {
        Capsule().fill(.primary.opacity(0.1)).frame(height: 4)
        Capsule().fill(Theme.accent).frame(width: width * fraction + knob / 2, height: 4)
        Circle().fill(.white).frame(width: knob, height: knob)
          .shadow(color: .black.opacity(0.22), radius: 1.5, y: 0.5)
          .overlay(Circle().strokeBorder(focus ? Theme.accent : .black.opacity(0.08), lineWidth: focus ? 2 : 0.5))
          .offset(x: width * fraction)
      }.frame(maxHeight: .infinity).contentShape(Rectangle())
        .gesture(
          DragGesture(minimumDistance: 0).onChanged { event in
            set(
              range.lowerBound + (event.location.x - knob / 2) / width
                * (range.upperBound - range.lowerBound))
          })
    }.frame(height: 22).focusable().focused($focus)
      .onMoveCommand { dir in
        if dir == .left || dir == .down { set(value - step) }
        if dir == .right || dir == .up { set(value + step) }
      }
      .accessibilityElement().accessibilityLabel(title)
      .accessibilityValue(String(format: "%.1f", value))
      .accessibilityAdjustableAction { dir in set(value + (dir == .increment ? step : -step)) }
  }
}

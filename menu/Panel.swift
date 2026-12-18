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
      .fill(.primary.opacity(hovering ? 0.42 : 0.22))
      .frame(width: hovering ? 40 : 32, height: 4)
      .animation(reduceMotion ? nil : .easeOut(duration: 0.15), value: hovering)
      .frame(maxWidth: .infinity).frame(height: floating ? 17 + PanelPlacement.extraHeight : 17)
      .overlay { DragSurface() }
      .onHover { hovering = $0 }
      .help(floating ? "Drag to move DevQ" : "Drag out to keep DevQ floating")
  }
}

struct Tuning: View {
  @ObservedObject var model: Dashboard
  let policy: Policy
  @Environment(\.colorScheme) var scheme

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
      .textFieldStyle(.plain).multilineTextAlignment(.trailing).monospacedDigit()
      .padding(.horizontal, 8).frame(width: 68, height: 27)
      .background(.primary.opacity(0.065), in: RoundedRectangle(cornerRadius: 8))
      .overlay(RoundedRectangle(cornerRadius: 8).stroke(.primary.opacity(0.08), lineWidth: 0.75))
      .disabled(!model.manual)
      .accessibilityLabel(["Load pacing", "Load hold", "Swap pacing", "Swap hold"][index])
  }
  private func pair(_ label: String, _ symbol: String, _ index: Int) -> some View {
    HStack(spacing: 9) {
      Image(systemName: symbol).foregroundStyle(index == 0 ? iris : sky).frame(width: 16)
      Text(label).font(.system(size: 12.5, weight: .medium))
      Spacer()
      field(index)
      field(index + 1)
    }
  }
  private func adjustment(
    _ name: String, _ icon: String, _ index: Int, _ range: ClosedRange<Double>, _ step: Double,
    _ scale: Double, _ unit: String
  ) -> some View {
    let value = Binding<Double>(
      get: { (model.manual ? model.draft[index] : policy.automatic.numbers[index]) / scale },
      set: { model.draft[index] = (($0 / step).rounded() * step * scale * 100).rounded() / 100 })
    return VStack(spacing: 4) {
      HStack {
        Image(systemName: icon).foregroundStyle(index == 4 ? iris : peach).frame(width: 18)
        Text(name).font(.system(size: 13, weight: .medium))
        Spacer()
        Text(String(format: "%.1f %@", value.wrappedValue, unit))
          .font(.system(size: 13, weight: .semibold, design: .rounded)).monospacedDigit()
          .foregroundStyle(iris)
      }
      Track(value: value, range: range, step: step, title: name, color: index == 4 ? iris : sky)
        .disabled(!model.manual).opacity(model.manual ? 1 : 0.48)
      Text(
        index == 4
          ? "Keep this memory outside the job budget."
          : "Slow new starts when scheduling delays reach this level."
      )
      .font(.system(size: 11.5)).foregroundStyle(.secondary)
      .frame(maxWidth: .infinity, alignment: .leading)
    }
  }

  var body: some View {
    VStack(spacing: 11) {
      HStack {
        Button {
          model.editing = false
        } label: {
          Image(systemName: "chevron.left").font(.system(size: 13, weight: .semibold)).frame(
            width: 28, height: 28
          )
          .background(.primary.opacity(0.07), in: Circle())
        }.buttonStyle(.plain).keyboardShortcut(.cancelAction).help("Back without saving")
        HStack {
          Text("Tuning").font(.system(size: 19, weight: .semibold))
          Spacer()
        }.frame(height: 36).overlay { DragSurface() }
        Button {
          model.apply()
        } label: {
          Text("Apply").font(.system(size: 13, weight: .semibold)).foregroundStyle(.white)
            .padding(.horizontal, 16).frame(height: 29).background(accent, in: Capsule())
        }.buttonStyle(.plain).keyboardShortcut(.defaultAction)
          .disabled(!valid || !changed || !model.current.online)
          .opacity(valid && changed && model.current.online ? 1 : 0.42)
      }.frame(height: 36)
      HStack(spacing: 2) {
        ForEach([false, true], id: \.self) { option in
          let chosen = option == model.manual
          Button {
            model.manual = option
          } label: {
            HStack(spacing: 7) {
              Image(systemName: option ? "slider.horizontal.3" : "waveform.path.ecg")
                .foregroundStyle(chosen ? iris : Color.secondary)
              Text(option ? "Manual" : "Automatic")
            }.font(.system(size: 13, weight: .medium)).frame(maxWidth: .infinity)
              .foregroundStyle(chosen ? .primary : .secondary).frame(height: 32)
              .background {
                if chosen {
                  Capsule().fill(.white.opacity(scheme == .dark ? 0.135 : 0.94)).shadow(
                    color: .black.opacity(0.06), radius: 3, y: 1)
                }
              }
              .contentShape(Capsule())
          }.buttonStyle(.plain).accessibilityAddTraits(chosen ? .isSelected : [])
        }
      }.padding(3).background(.primary.opacity(0.065), in: Capsule())
      Text(
        model.manual
          ? "DevQ still adapts to load. Your thresholds stay fixed until you switch back to Automatic."
          : "DevQ adjusts how many jobs can run using live measurements and learned job sizes."
      )
      .font(.system(size: 12.5)).foregroundStyle(.secondary).frame(
        maxWidth: .infinity, alignment: .leading
      )
      .fixedSize(horizontal: false, vertical: true)
      VStack(spacing: 11) {
        HStack(spacing: 9) {
          Text("Thresholds").font(.system(size: 13, weight: .semibold))
          Spacer()
          Text("Pace").frame(width: 68)
          Text("Hold").frame(width: 68)
        }.font(.caption).foregroundStyle(.secondary)
        pair("Load average", "cpu", 0)
        pair("Swap · MiB/s", "arrow.left.arrow.right", 2)
        Divider()
        Text(
          "The first limit spaces out new jobs. The second holds them in the queue until pressure eases."
        )
        .font(.system(size: 11.5)).foregroundStyle(.secondary).fixedSize(
          horizontal: false, vertical: true
        )
        .frame(maxWidth: .infinity, alignment: .leading)
      }.padding(15).modifier(GlassCard())
      VStack(spacing: 10) {
        adjustment(
          "Memory reserve", "memorychip", 4, 0...max(1, model.current.ram * 0.75), 0.1, 1024, "GiB")
        Divider()
        adjustment(
          "Wake delay", "waveform.path.ecg", 5, 0.5...max(20, policy.automatic.numbers[5]), 0.1, 1,
          "ms")
      }.padding(15).modifier(GlassCard())
      Spacer(minLength: 0)
      if let error = model.message {
        Text(error).font(.caption).foregroundStyle(.red).lineLimit(2)
      } else if !valid {
        Text("Use positive values with Pace below Hold.").font(.caption).foregroundStyle(.orange)
      } else if model.applying {
        ProgressView().controlSize(.small)
      } else {
        HStack {
          Text(
            model.manual ? "Thermal protection stays on." : "Adaptive scheduling is enabled."
          )
          .font(.system(size: 11.5)).foregroundStyle(.secondary)
          Spacer()
          if model.manual {
            Button("Reset") {
              model.draft = policy.automatic.numbers
              model.fields = model.draft.prefix(4).map { String(format: "%g", $0) }
            }.buttonStyle(.plain).foregroundStyle(iris)
          }
        }
      }
    }.disabled(model.applying)
  }
}

struct PopoverView: View {
  @ObservedObject var model: Dashboard
  @Environment(\.colorScheme) var scheme
  var snap: Snapshot { model.current }
  var dark: Bool { scheme == .dark }
  var healthyColor: Color { dark ? mint : Color(red: 0.05, green: 0.52, blue: 0.40) }
  var statusColor: Color {
    if snap.thermal == "critical" { return .red }
    return snap.gate == "open" && snap.waiting.isEmpty ? healthyColor : .orange
  }

  var header: some View {
    HStack(spacing: 8) {
      HStack(spacing: 8) {
        Image(nsImage: Art.icon(96)).resizable().interpolation(.high).frame(width: 34, height: 34)
          .padding(.leading, -3)
        Text("DevQ").font(.system(size: 18, weight: .semibold)).tracking(-0.4)
        Spacer()
        if snap.online {
          HStack(spacing: 6) {
            Circle().fill(statusColor).frame(width: 6, height: 6)
              .shadow(color: statusColor.opacity(0.55), radius: 3)
            Text(snap.gateTitle)
              .font(.system(size: 11.5, weight: .medium))
          }.padding(.horizontal, 10).padding(.vertical, 5).foregroundStyle(statusColor)
            .background(statusColor.opacity(dark ? 0.10 : 0.09), in: Capsule())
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
        Button("Jev learning…") { model.configuringJev = true }
        Divider()
        Button("Open DevQ folder") { NSWorkspace.shared.open(Local.directory) }
        Button("Open guide") {
          NSWorkspace.shared.open(Local.home.appendingPathComponent(".local/share/devq/README.md"))
        }
        Divider()
        Button("Quit DevQ menu") { model.quit() }.keyboardShortcut("q")
      } label: {
        Image(systemName: "ellipsis").font(.system(size: 15, weight: .semibold)).frame(
          width: 24, height: 24)
      }.menuStyle(.borderlessButton).menuIndicator(.hidden).fixedSize().help("More options")
    }
  }
  var overview: some View {
    VStack(spacing: 0) {
      header.padding(.bottom, 14)
      if snap.online {
        Activity(model: model).padding(.bottom, 16)
        Workers(model: model).frame(height: 165).padding(.bottom, 9)
        Divider().opacity(0.6)
        HStack(spacing: 7) {
          Image(systemName: "memorychip").font(.system(size: 13, weight: .medium))
            .foregroundStyle(snap.pressure >= 4 ? .red : snap.pressure >= 2 ? .orange : healthyColor)
          Text(
            snap.pressure >= 4
              ? "Critical memory pressure" : snap.pressure >= 2 ? "Elevated memory pressure" : "Normal memory pressure"
          )
          .font(.system(size: 12, weight: .medium)).foregroundStyle(.secondary)
          Spacer()
          Button {
            model.edit()
          } label: {
            HStack(spacing: 7) {
              Image(systemName: "slider.horizontal.3").font(.system(size: 12, weight: .semibold))
              Text(model.policy?.manual == true ? "Manual" : "Automatic").font(
                .system(size: 12.5, weight: .medium))
              Image(systemName: "chevron.right").font(.system(size: 9, weight: .bold))
                .foregroundStyle(.secondary)
            }.padding(.horizontal, 11).frame(height: 29).background(
              .primary.opacity(0.075), in: Capsule()
            )
            .overlay(Capsule().strokeBorder(.primary.opacity(0.065), lineWidth: 0.65))
          }.buttonStyle(.plain).disabled(model.policy == nil).help("Tune admission thresholds")
            .accessibilityLabel("Tune thresholds")
        }.padding(.top, 12)
      } else {
        Spacer()
        Image(systemName: "waveform.slash").font(.system(size: 33)).foregroundStyle(.secondary)
        Text("Controller unavailable").font(.headline).padding(.vertical, 10)
        Text(
          "DevQ is off or data is stale. Check devq status in Terminal. The panel reconnects automatically."
        )
        .font(.callout).foregroundStyle(.secondary).multilineTextAlignment(.center).padding(
          .horizontal, 25)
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
    }.padding(.horizontal, 21).padding(.vertical, 17)
      .frame(width: PanelPlacement.size.width, height: PanelPlacement.size.height, alignment: .top)
      .padding(.top, model.floating ? PanelPlacement.extraHeight : 0)
      .overlay(alignment: .top) { Grip(floating: model.floating) }
      .overlay(alignment: .topLeading) {
        if model.floating {
          Button(action: model.close) {
            Image(systemName: "xmark.circle.fill")
              .font(.system(size: 13, weight: .medium))
              .foregroundStyle(.secondary)
              .frame(width: 24, height: 24).contentShape(Circle())
          }.buttonStyle(.plain).help("Close widget").accessibilityLabel("Close widget")
            .keyboardShortcut("w").padding(.leading, 7).padding(.top, 6).transition(.opacity)
        }
      }
      .background {
        ZStack {
          Rectangle().fill(.ultraThinMaterial)
          (dark
            ? Color(red: 0.075, green: 0.082, blue: 0.12)
            : Color(red: 0.965, green: 0.97, blue: 0.995)).opacity(dark ? 0.68 : 0.58)
          RadialGradient(
            colors: [Color(red: 0.51, green: 0.33, blue: 1).opacity(dark ? 0.19 : 0.13), .clear],
            center: .init(x: 0.05, y: 0.04), startRadius: 0, endRadius: 285)
          RadialGradient(
            colors: [Color(red: 0.14, green: 0.68, blue: 1).opacity(dark ? 0.105 : 0.085), .clear],
            center: .init(x: 1.06, y: 0.28), startRadius: 0, endRadius: 250)
        }
      }
      .clipShape(RoundedRectangle(cornerRadius: 20, style: .continuous))
      .overlay {
        RoundedRectangle(cornerRadius: 20, style: .continuous)
          .strokeBorder(.primary.opacity(0.13), lineWidth: 0.75).allowsHitTesting(false)
      }
      .frame(maxHeight: .infinity, alignment: .top)
  }
}

struct Track: View {
  @Binding var value: Double
  let range: ClosedRange<Double>
  let step: Double
  let title: String
  let color: Color
  @FocusState var focus: Bool
  private func set(_ x: Double) { value = min(range.upperBound, max(range.lowerBound, x)) }
  var body: some View {
    GeometryReader { geometry in
      let width = max(1, geometry.size.width - 18)
      let fraction = max(
        0, min(1, (value - range.lowerBound) / (range.upperBound - range.lowerBound)))
      ZStack(alignment: .leading) {
        Capsule().fill(.primary.opacity(0.12)).frame(height: 6)
        Capsule().fill(
          LinearGradient(
            colors: [color.opacity(0.75), color], startPoint: .leading, endPoint: .trailing)
        )
        .frame(width: width * fraction + 9, height: 6)
        Circle().fill(.white).frame(width: 18, height: 18)
          .shadow(color: .black.opacity(0.25), radius: 2, y: 1)
          .overlay(Circle().stroke(focus ? color : .clear, lineWidth: 2))
          .offset(x: width * fraction)
      }.frame(maxHeight: .infinity).contentShape(Rectangle())
        .gesture(
          DragGesture(minimumDistance: 0).onChanged { event in
            set(
              range.lowerBound + (event.location.x - 9) / width
                * (range.upperBound - range.lowerBound))
          })
    }.frame(height: 24).focusable().focused($focus)
      .onMoveCommand { dir in
        if dir == .left || dir == .down { set(value - step) }
        if dir == .right || dir == .up { set(value + step) }
      }
      .accessibilityElement().accessibilityLabel(title)
      .accessibilityValue(String(format: "%.1f", value))
      .accessibilityAdjustableAction { dir in set(value + (dir == .increment ? step : -step)) }
  }
}

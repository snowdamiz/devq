import SwiftUI

// One accent, the user's system accent. Color otherwise only carries state.
enum Theme {
  static let accent = Color.accentColor
  static let positive = Color.green
  static let caution = Color.orange
  static let critical = Color.red
  static let inset: CGFloat = 16
  static let radius: CGFloat = 10
}

enum Scale {
  static let display = Font.system(size: 34, weight: .medium).monospacedDigit()
  static let title = Font.system(size: 15, weight: .semibold)
  static let body = Font.system(size: 13)
  static let callout = Font.system(size: 12)
  static let caption = Font.system(size: 11)
  static let micro = Font.system(size: 10)
}

struct Surface: ViewModifier {
  @Environment(\.colorScheme) private var scheme
  var radius = Theme.radius
  func body(content: Content) -> some View {
    let shape = RoundedRectangle(cornerRadius: radius, style: .continuous)
    content
      .background(scheme == .dark ? Color.white.opacity(0.045) : Color.white.opacity(0.72), in: shape)
      .overlay(shape.strokeBorder(Color.primary.opacity(scheme == .dark ? 0.09 : 0.07), lineWidth: 0.5))
  }
}

struct FieldChrome: ViewModifier {
  @Environment(\.colorScheme) private var scheme
  @Environment(\.isEnabled) private var enabled
  func body(content: Content) -> some View {
    let shape = RoundedRectangle(cornerRadius: 6, style: .continuous)
    content
      .background(scheme == .dark ? Color.black.opacity(enabled ? 0.22 : 0.1) : Color.white.opacity(enabled ? 1 : 0.5), in: shape)
      .overlay(shape.strokeBorder(Color.primary.opacity(0.12), lineWidth: 0.5))
  }
}

struct PrimaryButton: ButtonStyle {
  func makeBody(configuration: Configuration) -> some View { Chrome(configuration: configuration) }
  private struct Chrome: View {
    let configuration: Configuration
    @Environment(\.isEnabled) private var enabled
    var body: some View {
      configuration.label
        .font(Scale.callout.weight(.semibold)).foregroundStyle(.white)
        .padding(.horizontal, 12).frame(height: 24)
        .background(Theme.accent, in: RoundedRectangle(cornerRadius: 6, style: .continuous))
        .overlay(configuration.isPressed ? Color.black.opacity(0.12) : .clear)
        .clipShape(RoundedRectangle(cornerRadius: 6, style: .continuous))
        .opacity(enabled ? 1 : 0.4)
    }
  }
}

struct QuietButton: ButtonStyle {
  func makeBody(configuration: Configuration) -> some View { Chrome(configuration: configuration) }
  private struct Chrome: View {
    let configuration: Configuration
    @Environment(\.isEnabled) private var enabled
    @State private var hover = false
    var body: some View {
      let shape = RoundedRectangle(cornerRadius: 6, style: .continuous)
      configuration.label
        .font(Scale.callout.weight(.medium))
        .padding(.horizontal, 10).frame(height: 24)
        .background(Color.primary.opacity(configuration.isPressed ? 0.12 : hover ? 0.08 : 0.05), in: shape)
        .overlay(shape.strokeBorder(Color.primary.opacity(0.08), lineWidth: 0.5))
        .contentShape(shape)
        .opacity(enabled ? 1 : 0.4)
        .onHover { hover = $0 }
    }
  }
}

struct IconButton: ButtonStyle {
  func makeBody(configuration: Configuration) -> some View { Chrome(configuration: configuration) }
  private struct Chrome: View {
    let configuration: Configuration
    @State private var hover = false
    var body: some View {
      configuration.label
        .font(.system(size: 12, weight: .semibold)).foregroundStyle(.secondary)
        .frame(width: 24, height: 24)
        .background(
          Color.primary.opacity(configuration.isPressed ? 0.12 : hover ? 0.07 : 0),
          in: RoundedRectangle(cornerRadius: 6, style: .continuous)
        )
        .contentShape(Rectangle())
        .onHover { hover = $0 }
    }
  }
}

struct Segmented<Value: Hashable, Label: View>: View {
  let options: [Value]
  let selection: Value
  let describe: (Value) -> String
  let select: (Value) -> Void
  @ViewBuilder let label: (Value, Bool) -> Label
  @Environment(\.colorScheme) private var scheme

  var body: some View {
    HStack(spacing: 2) {
      ForEach(options, id: \.self) { option in
        let chosen = option == selection
        Button {
          select(option)
        } label: {
          label(option, chosen)
            .foregroundStyle(chosen ? Color.primary : Color.secondary)
            .frame(maxWidth: .infinity, maxHeight: .infinity)
            .background {
              if chosen {
                RoundedRectangle(cornerRadius: 5, style: .continuous)
                  .fill(scheme == .dark ? Color.white.opacity(0.13) : .white)
                  .shadow(color: .black.opacity(scheme == .dark ? 0.3 : 0.1), radius: 1, y: 0.5)
              }
            }
            .contentShape(Rectangle())
        }
        .buttonStyle(.plain).accessibilityLabel(describe(option))
        .accessibilityAddTraits(chosen ? .isSelected : [])
      }
    }
    .padding(2)
    .background(Color.primary.opacity(scheme == .dark ? 0.07 : 0.06), in: RoundedRectangle(cornerRadius: 7, style: .continuous))
  }
}

struct Hairline: View {
  var body: some View { Rectangle().fill(Color.primary.opacity(0.09)).frame(height: 0.5) }
}

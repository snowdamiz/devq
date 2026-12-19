import AppKit
import SwiftUI

final class JevController: ObservableObject {
  @Published private(set) var status = JevStatus()
  @Published private(set) var saving = false
  private let worker = JevLearning(directory: Local.directory, lanes: JevLearning.maximumReviews,
                                   reviewParent: JevAPI.reviewParent, classifyGroup: JevAPI.classifyGroup,
                                   verifyService: JevAPI.verifyService)
  private var timer: Timer?
  private var revision = 0
  private var active = [UUID: Task<Void, Never>]()

  func start() {
    Task { @MainActor in
      status = await worker.start()
      schedule()
    }
  }

  private func schedule() {
    timer?.invalidate()
    guard status.enabled else { return }
    let refresh = Timer(timeInterval: 0.10, repeats: true) { [weak self] _ in
      self?.poll()
    }
    refresh.tolerance = 0.02
    RunLoop.main.add(refresh, forMode: .common)
    timer = refresh
  }

  private func poll() {
    guard active.count < JevLearning.maximumReviews else { return }
    let stamp = revision, id = UUID()
    active[id] = Task { @MainActor in
      defer { active.removeValue(forKey: id) }
      let update = await worker.poll()
      guard stamp == revision, !Task.isCancelled else { return }
      if status != update { status = update }
    }
  }

  func setApplying(_ value: Bool) {
    guard !saving else { return }
    Task { @MainActor in status = await worker.setApplying(value) }
  }

  func configure(_ key: String?) {
    guard !saving else { return }
    saving = true
    revision += 1
    timer?.invalidate()
    for request in active.values { request.cancel() }
    active.removeAll()
    Task { @MainActor in
      if let key { status = await worker.connect(key) }
      else { status = await worker.disconnect() }
      saving = false
      schedule()
    }
  }
}

struct JevSettings: View {
  @ObservedObject var controller: JevController
  let snapshot: Snapshot
  let back: () -> Void
  @State private var key = ""
  private var status: JevStatus { controller.status }

  private func number(_ value: Int, _ name: String) -> some View {
    VStack(alignment: .leading, spacing: 3) {
      Text(name).font(Scale.caption).foregroundStyle(.secondary)
      Text(value, format: .number).font(Scale.title.monospacedDigit())
    }.frame(maxWidth: .infinity, alignment: .leading)
  }

  private func heading(_ title: String, _ symbol: String) -> some View {
    HStack(spacing: 7) {
      Image(systemName: symbol).font(.system(size: 12, weight: .medium)).foregroundStyle(.secondary)
        .frame(width: 16)
      Text(title).font(Scale.body.weight(.semibold))
    }.accessibilityElement(children: .combine)
  }

  private func category(_ value: Int, _ name: String, _ color: Color) -> some View {
    HStack(spacing: 5) {
      Circle().fill(color).frame(width: 6, height: 6)
      Text("\(value.formatted()) \(name)").monospacedDigit()
    }.font(Scale.caption).accessibilityElement(children: .combine)
  }

  private var roles: some View {
    VStack(alignment: .leading, spacing: 12) {
      HStack {
        heading("Live processes", "square.stack.3d.up")
        Spacer()
        if let live = snapshot.liveRoles {
          Text("\(live.reviewed) of \(live.total) reviewed")
            .font(Scale.caption).monospacedDigit().foregroundStyle(.secondary)
        }
      }
      if let live = snapshot.liveRoles {
        GeometryReader { bounds in
          let unit = bounds.size.width / CGFloat(max(1, live.reviewed))
          HStack(spacing: 0) {
            Theme.accent.frame(width: unit * CGFloat(live.development))
            Color.teal.frame(width: unit * CGFloat(live.protected))
            Color.secondary.opacity(0.45).frame(maxWidth: .infinity)
          }.clipShape(Capsule())
        }.frame(height: 6).accessibilityHidden(true)
        HStack(spacing: 4) {
          category(live.development, "development", Theme.accent)
          Spacer(minLength: 0)
          category(live.protected, "protected", .teal)
          Spacer(minLength: 0)
          category(live.uncertain, "uncertain", .secondary)
        }.lineLimit(1).minimumScaleFactor(0.86)
          .help("Reviewed processes only. \(live.pending) awaiting a role, \(snapshot.jevOverflow ?? 0) beyond capacity.")
      } else {
        Text("Live roles unavailable").font(Scale.callout).foregroundStyle(.secondary)
      }
    }.padding(14).modifier(Surface())
  }

  private var queue: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        heading("Queue impact", "list.bullet")
        Spacer()
        if !snapshot.online {
          Text("Controller offline").foregroundStyle(.secondary)
        } else if status.applying && snapshot.jevMode != "apply" {
          Text("Needs Automatic mode").foregroundStyle(Theme.caution)
        } else if !status.applying {
          Text("Observing only").foregroundStyle(.secondary)
        }
      }
      if snapshot.online, let queued = snapshot.jevQueued, let protected = snapshot.jevProtected {
        HStack {
          Text("Since start").foregroundStyle(.secondary)
          Spacer()
          Text("\(queued) queued · \(protected) protected").monospacedDigit()
        }.help(snapshot.jevImpactHelp)
      }
      Hairline()
      HStack {
        Text("Apply roles to new jobs").font(Scale.body.weight(.medium))
        Spacer()
        Toggle("Apply roles to new jobs", isOn: Binding(
          get: { status.applying }, set: { controller.setApplying($0) }
        )).toggleStyle(.switch).controlSize(.small).labelsHidden()
      }.help("Jev assigns roles. DevQ checks confidence, safety and available resources.")
    }.font(Scale.callout).padding(14).modifier(Surface())
  }

  private var usage: some View {
    VStack(alignment: .leading, spacing: 10) {
      HStack {
        heading("Cached patterns", "archivebox")
        Spacer()
        Text("\(status.known.formatted()) saved · \(status.pending) pending")
          .monospacedDigit().foregroundStyle(.secondary)
      }.font(Scale.callout)
        .help("Includes exited processes and repeated inputs. \(status.tentative) saved roles below 85% confidence.")
      Hairline()
      heading("Usage today", "chart.bar")
      HStack {
        number(status.calls, "Calls")
          .help("All attempts, including key verification and retries. Resets at midnight UTC.")
        number(status.tokens, "Input tokens")
      }
    }.padding(14).modifier(Surface())
  }

  private var setup: some View {
    VStack(alignment: .leading, spacing: 12) {
      heading("Classify all processes", "square.stack.3d.up")
      Text("TypeSafe receives process names, command words, file names, flags, relatives and activity for every visible process on your account.")
        .font(Scale.callout).foregroundStyle(.secondary)
      Hairline()
      HStack {
        Text("TypeSafe API key").font(Scale.callout.weight(.semibold))
        Spacer()
        Link("Get a key ↗", destination: URL(string: "https://console.typesafe.ai/keys")!)
          .font(Scale.callout).foregroundStyle(Theme.accent)
      }
      SecureField("Paste key", text: $key).textFieldStyle(.plain).font(Scale.body)
        .padding(.horizontal, 9).frame(height: 28).modifier(FieldChrome())
        .onSubmit { if !key.isEmpty { connect() } }
      Text("Saved in a private file on this Mac. TypeSafe bills for usage.")
        .font(Scale.caption).foregroundStyle(.secondary)
    }.padding(14).modifier(Surface())
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 14) {
      ScreenHeader(title: "Jev roles", backHelp: "Back to DevQ", back: back) { EmptyView() }
      if status.enabled {
        roles
        queue
        usage
      } else {
        setup
      }
      Spacer(minLength: 0)
      VStack(alignment: .leading, spacing: 10) {
        HStack(spacing: 6) {
          if controller.saving {
            ProgressView().controlSize(.small)
            Text(status.enabled ? "Disconnecting…" : "Verifying key…")
          } else {
            Text(status.message)
          }
        }.font(Scale.caption).foregroundStyle(.secondary)
        Hairline()
        HStack {
          Link("Privacy ↗", destination: URL(string: "https://help.typesafe.ai/articles/5974925716")!)
            .help("TypeSafe can see command words, including file names and some argument values, plus process names, relatives and activity flags. Full paths and the environment stay local.")
            .font(Scale.callout).foregroundStyle(Theme.accent)
          Spacer()
          if status.enabled {
            Button("Disconnect and remove key") { controller.configure(nil) }
              .buttonStyle(QuietButton())
          } else {
            Button("Verify and enable", action: connect)
              .buttonStyle(PrimaryButton()).disabled(key.isEmpty)
          }
        }
      }
    }
    .font(Scale.body).fixedSize(horizontal: false, vertical: false)
    .disabled(controller.saving)
  }

  private func connect() {
    controller.configure(key)
    key = ""
  }
}

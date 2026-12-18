import AppKit
import SwiftUI

final class JevController: ObservableObject {
  @Published private(set) var status = JevStatus()
  @Published private(set) var saving = false
  private let worker = JevLearning(directory: Local.directory)
  private var timer: Timer?
  private var revision = 0
  private var active: Task<Void, Never>?

  func start() {
    Task { @MainActor in
      status = await worker.start()
      schedule()
    }
  }

  private func schedule() {
    timer?.invalidate()
    guard status.enabled else { return }
    timer = Timer.scheduledTimer(withTimeInterval: 1, repeats: true) { [weak self] _ in
      self?.poll()
    }
    timer?.tolerance = 0.15
  }

  private func poll() {
    let stamp = revision
    let request = Task { @MainActor in
      let update = await worker.tick()
      guard stamp == revision, !Task.isCancelled else { return }
      status = update
    }
    if active == nil {
      active = request
      Task { @MainActor in
        await request.value
        if revision == stamp { active = nil }
      }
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
    active?.cancel()
    active = nil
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

  var body: some View {
    VStack(alignment: .leading, spacing: 12) {
      ScreenHeader(title: "Jev roles", backHelp: "Back to DevQ", back: back) { EmptyView() }
      VStack(alignment: .leading, spacing: 10) {
        heading(status.enabled ? "Process roles" : "Recognize background work", "square.stack.3d.up")
        if status.enabled {
          HStack {
            number(status.known, "Reviewed")
            number(status.pending, "Pending")
            number(status.calls, "Calls today").help("All Jev attempts today, including earlier versions. Resets at midnight UTC.")
          }
          Hairline()
          HStack {
            Text("\(status.development) development")
            Spacer()
            Text("\(status.protected) protected")
            Spacer()
            Text("\(status.uncertain) uncertain")
          }.font(Scale.callout.weight(.medium)).monospacedDigit()
          Text("\(status.tentative) role predictions below 85% confidence")
            .foregroundStyle(.secondary)
            .help("Included in the development and protected totals. Uncertain means Jev could not choose a role. Each pattern is counted once.")
        } else {
          Text("Jev helps identify unfamiliar background processes. Start in observation mode and review its suggestions here.")
            .foregroundStyle(.secondary)
        }
      }
      .font(Scale.callout).fixedSize(horizontal: false, vertical: true)
      .frame(maxWidth: .infinity, alignment: .leading).padding(14).modifier(Surface())
      if status.enabled {
        VStack(alignment: .leading, spacing: 6) {
          if snapshot.online, let candidates = snapshot.jevCandidates, let exclusions = snapshot.jevExclusions,
             let queued = snapshot.jevQueued, let protected = snapshot.jevProtected {
            HStack {
              Text("Suggested now").foregroundStyle(.secondary)
              Spacer()
              Text("\(candidates) to queue · \(exclusions) to protect").monospacedDigit()
            }.help("Distinct recent patterns that differ from local rules, subject to safety checks.")
            HStack {
              Text("Since start").foregroundStyle(.secondary)
              Spacer()
              Text("\(queued) queued · \(protected) protected").fontWeight(.medium).monospacedDigit()
            }.help("Jobs paused by a Jev promotion and jobs excluded from control by Jev since the controller started.")
            Hairline().padding(.vertical, 3)
          }
          HStack {
            Text("Apply roles to new jobs").font(Scale.body.weight(.semibold))
            Spacer()
            Toggle("Apply roles to new jobs", isOn: Binding(
              get: { status.applying }, set: { controller.setApplying($0) }
            )).toggleStyle(.switch).controlSize(.small).labelsHidden()
          }
          Text(snapshot.jevMode == "apply" && status.applying ?
            "DevQ checks local evidence and confidence before applying any role." :
            status.applying ? "Observing only. Applying roles requires Automatic mode and a live controller." :
            "Observing only. Suggestions do not change the queue.")
            .font(Scale.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }.font(Scale.callout)
      }
      VStack(alignment: .leading, spacing: 6) {
        heading("What goes to TypeSafe", "lock.shield")
        Group {
          Text("Only categories for the tool, task, entry point, ancestry, launch, origin and behavior.")
          Text("Commands, paths, unknown names and resource use stay on this Mac.")
            .foregroundStyle(.secondary)
        }.font(Scale.callout).fixedSize(horizontal: false, vertical: true)
      }
      if !status.enabled {
        VStack(alignment: .leading, spacing: 7) {
          HStack {
            Text("TypeSafe API key").font(Scale.callout.weight(.semibold))
            Spacer()
            Link("Get a key ↗", destination: URL(string: "https://console.typesafe.ai/keys")!)
              .font(Scale.callout).foregroundStyle(Theme.accent)
          }
          SecureField("Paste key", text: $key).textFieldStyle(.plain).font(Scale.body)
            .padding(.horizontal, 9).frame(height: 28).modifier(FieldChrome())
            .onSubmit { if !key.isEmpty { connect() } }
          Text("Saved in Keychain after one test request. Usage is billed by TypeSafe. Up to 5,000 calls per day.")
            .font(Scale.caption).foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
      } else {
        Text("\(status.calls.formatted()) / 5,000 calls · \(status.tokens.formatted()) input tokens today")
          .font(Scale.caption).monospacedDigit().foregroundStyle(.secondary)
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

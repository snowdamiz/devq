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
    VStack(alignment: .leading, spacing: 4) {
      Text(name).font(.system(size: 11, weight: .medium)).foregroundStyle(.secondary)
      Text(value, format: .number).font(.system(size: 23, weight: .semibold, design: .rounded))
    }.frame(maxWidth: .infinity, alignment: .leading)
  }

  var body: some View {
    VStack(alignment: .leading, spacing: 13) {
      HStack {
        Button(action: back) {
          Image(systemName: "chevron.left").font(.system(size: 13, weight: .semibold))
            .frame(width: 28, height: 28).background(.primary.opacity(0.07), in: Circle())
        }.buttonStyle(.plain).help("Back to DevQ")
        HStack {
          Text("Jev roles").font(.system(size: 19, weight: .semibold))
          Spacer()
        }.frame(height: 36).overlay { DragSurface() }
      }
      VStack(alignment: .leading, spacing: 10) {
        Label(status.enabled ? "Process roles" : "Recognize background work",
              systemImage: "square.stack.3d.up.fill").font(.headline).foregroundStyle(iris)
        if status.enabled {
          HStack {
            number(status.known, "Reviewed")
            number(status.pending, "Pending")
            number(status.calls, "Calls today").help("All Jev attempts today, including earlier versions. Resets at midnight UTC.")
          }
          Divider()
          HStack {
            Text("\(status.development) development")
            Spacer()
            Text("\(status.protected) protected")
            Spacer()
            Text("\(status.uncertain) uncertain")
          }.font(.system(size: 12, weight: .medium)).monospacedDigit()
          Text("\(status.tentative) role predictions below 85% confidence")
            .font(.callout).foregroundStyle(.secondary)
            .help("Included in the development and protected totals. Uncertain means Jev could not choose a role. Each pattern is counted once.")
        } else {
          Text("Jev helps identify unfamiliar background processes. Start in observation mode and review its suggestions here.")
        }
      }.frame(maxWidth: .infinity, alignment: .leading).padding(16).modifier(GlassCard())
      if status.enabled {
        VStack(alignment: .leading, spacing: 6) {
          if snapshot.online, let candidates = snapshot.jevCandidates, let exclusions = snapshot.jevExclusions,
             let queued = snapshot.jevQueued, let protected = snapshot.jevProtected {
            HStack {
              Text("Suggested now").foregroundStyle(.secondary)
              Spacer()
              Text("\(candidates) to queue · \(exclusions) to protect")
            }.help("Distinct recent patterns that differ from local rules, subject to safety checks.")
            HStack {
              Text("Since start").foregroundStyle(.secondary)
              Spacer()
              Text("\(queued) queued · \(protected) protected").fontWeight(.medium)
            }.help("Jobs paused by a Jev promotion and jobs excluded from control by Jev since the controller started.")
            Divider().padding(.vertical, 3)
          }
          Toggle("Apply roles to new jobs", isOn: Binding(
            get: { status.applying }, set: { controller.setApplying($0) }
          )).toggleStyle(.switch).controlSize(.small).font(.headline)
          Text(snapshot.jevMode == "apply" && status.applying ?
            "DevQ checks local evidence and confidence before applying any role." :
            status.applying ? "Observing only. Applying roles requires Automatic mode and a live controller." :
            "Observing only. Suggestions do not change the queue.")
            .foregroundStyle(.secondary).fixedSize(horizontal: false, vertical: true)
        }
      }
      VStack(alignment: .leading, spacing: 7) {
        Label("What goes to TypeSafe", systemImage: "lock.shield")
          .font(.headline)
        Text("Only categories for the tool, task, entry point, ancestry, launch, origin and behavior.")
        Text("Commands, paths, unknown names and resource use stay on this Mac.")
          .foregroundStyle(.secondary)
      }
      if !status.enabled {
        VStack(alignment: .leading, spacing: 8) {
          HStack {
            Text("TypeSafe API key").font(.headline)
            Spacer()
            Link("Get a key ↗", destination: URL(string: "https://console.typesafe.ai/keys")!)
          }
          SecureField("Paste key", text: $key).textFieldStyle(.roundedBorder)
            .onSubmit { if !key.isEmpty { connect() } }
          Text("Saved in Keychain after one test request. Usage is billed by TypeSafe. Up to 5,000 calls per day.")
            .font(.callout).foregroundStyle(.secondary)
        }
      } else {
        Text("\(status.calls.formatted()) / 5,000 calls · \(status.tokens.formatted()) input tokens today")
          .font(.callout).foregroundStyle(.secondary)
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
        }.font(.callout).foregroundStyle(.secondary)
        HStack {
          Link("Privacy ↗", destination: URL(string: "https://help.typesafe.ai/articles/5974925716")!)
          Spacer()
          if status.enabled {
            Button("Disconnect and remove key") { controller.configure(nil) }
          } else {
            Button("Verify and enable", action: connect)
              .buttonStyle(.borderedProminent).disabled(key.isEmpty)
          }
        }
      }
    }
    .font(.system(size: 13)).fixedSize(horizontal: false, vertical: false)
    .disabled(controller.saving)
  }

  private func connect() {
    controller.configure(key)
    key = ""
  }
}

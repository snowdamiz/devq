import AppKit
import SwiftUI

// The same window opens below the status item and becomes the floating widget.
// AppKit owns the entire drag. Its origin is set only while the window is hidden.
final class DashboardPanel: NSPanel {
  override var canBecomeKey: Bool { true }
  var cancel: () -> Void = {}

  override func cancelOperation(_ sender: Any?) { cancel() }

  // Accessory apps have no Edit menu to route Command-V to the secure editor.
  override func performKeyEquivalent(with event: NSEvent) -> Bool {
    if event.modifierFlags.intersection(.deviceIndependentFlagsMask) == .command,
      event.charactersIgnoringModifiers == "v", let editor = firstResponder as? NSTextView,
      editor.isEditable {
      editor.paste(nil)
      return true
    }
    return super.performKeyEquivalent(with: event)
  }
}

final class MenuController: NSObject, NSApplicationDelegate, NSWindowDelegate {
  let model = Dashboard()
  var item: NSStatusItem!
  var timer: Timer?
  var renderWindow: NSWindow?
  var host: NSHostingController<PopoverView>!
  private let panel = DashboardPanel(
    contentRect: NSRect(origin: .zero, size: PanelPlacement.contentSize(floating: true)),
    styleMask: [.borderless, .nonactivatingPanel], backing: .buffered, defer: true)
  private var anchor: PanelPlacement?

  func applicationDidFinishLaunching(_ note: Notification) {
    let args = CommandLine.arguments
    if args.count == 3 && args[1] == "--icons" {
      do { try Art.makeIcons(in: URL(fileURLWithPath: args[2])) } catch {
        NSLog("%@", error.localizedDescription)
        exit(1)
      }
      exit(0)
    }
    item = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
    let button = item.button!
    button.image = Art.status
    button.imagePosition = .imageLeading
    button.font = .monospacedDigitSystemFont(ofSize: 11, weight: .medium)
    button.target = self
    button.action = #selector(toggle)
    button.setAccessibilityLabel("DevQ workload queue")
    model.updateItem = { [weak button] s in
      button?.title = s.waiting.isEmpty ? "" : " \(s.waiting.count)"
      button?.appearsDisabled = !s.online
      button?.toolTip =
        s.online
        ? "DevQ · \(s.jobs.count) jobs · \(s.waiting.count) waiting · \(Int(s.cpu.rounded()))% CPU"
        : "DevQ · No live data"
    }
    model.quit = { NSApp.terminate(nil) }
    host = NSHostingController(rootView: PopoverView(model: model))
    host.sizingOptions = []
    panel.isFloatingPanel = true
    panel.level = .floating
    panel.hidesOnDeactivate = false
    panel.isOpaque = false
    panel.backgroundColor = .clear
    panel.hasShadow = true
    panel.isMovable = true
    panel.isMovableByWindowBackground = false
    panel.isReleasedWhenClosed = false
    panel.isRestorable = false
    panel.collectionBehavior = [.moveToActiveSpace, .fullScreenAuxiliary]
    panel.title = "DevQ"
    panel.delegate = self
    panel.cancel = { [weak self] in
      guard let self else { return }
      if self.model.configuringJev {
        self.model.configuringJev = false
      } else if self.model.editing && !self.model.applying {
        self.model.editing = false
      } else if !self.model.applying {
        self.dismiss()
      }
    }
    model.close = { [weak self] in self?.dismiss() }
    model.refresh()
    timer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in
      self?.model.poll()
    }
    timer?.tolerance = 0.2
    if args.count == 3 && args[1] == "--capture" {
      model.open = true
      model.refresh(true)
      model.tab = model.current.initialTab
      let screen = NSScreen.screens.max(by: { $0.backingScaleFactor < $1.backingScaleFactor })
      let panel = NSWindow(
        contentRect: NSRect(origin: CGPoint(x: 120, y: 140), size: PanelPlacement.size), styleMask: .borderless,
        backing: .buffered, defer: false, screen: screen)
      renderWindow = panel
      panel.isOpaque = false
      panel.backgroundColor = .clear
      panel.contentViewController = host
      panel.appearance = NSAppearance(named: .darkAqua)
      panel.ignoresMouseEvents = true
      panel.alphaValue = 0
      panel.orderBack(nil)
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) {
        self.capture(URL(fileURLWithPath: args[2]), step: 0)
      }
    } else {
      model.jev.start()
      panel.contentViewController = host
      if args.contains("--show") {
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { self.show() }
      }
    }
  }

  func show() {
    guard !panel.isVisible, let button = item.button, let bar = button.window,
      let screen = bar.screen else { return }
    let rect = bar.convertToScreen(button.convert(button.bounds, to: nil))
    let placement = PanelPlacement(button: rect, visible: screen.visibleFrame)
    model.open = true
    model.refresh(true)
    if !model.editing { model.tab = model.current.initialTab }
    panel.setFrame(NSRect(origin: placement.hostOrigin, size: PanelPlacement.contentSize(floating: true)),
                   display: false)
    anchor = placement
    panel.makeKeyAndOrderFront(nil)
  }

  func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool {
    show()
    return false
  }

  @objc func toggle() {
    if panel.isVisible { dismiss() } else { show() }
  }

  func windowDidMove(_ notification: Notification) {
    let origin = CGPoint(x: panel.frame.minX, y: panel.frame.maxY - PanelPlacement.size.height)
    guard panel.isVisible, let anchor, anchor.hasDetached(at: origin) else { return }
    self.anchor = nil
    let reduce = NSWorkspace.shared.accessibilityDisplayShouldReduceMotion
    withAnimation(reduce ? nil : .easeOut(duration: 0.18)) { model.floating = true }
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.2) { [weak self] in self?.panel.invalidateShadow() }
  }

  func windowDidResignKey(_ notification: Notification) {
    if !model.floating { dismiss() }
  }

  private func dismiss() {
    guard model.open else { return }
    model.open = false
    anchor = nil
    panel.orderOut(nil)
    model.floating = false
    model.configuringJev = false
    if !model.applying { model.editing = false }
  }

  // Snapshot the real hosting view only. No desktop capture or fixture data.
  func capture(_ folder: URL, step: Int) {
    let names = ["overview", "widget", "tuning", "light", "jev"]
    model.floating = step == 1
    renderWindow?.setContentSize(PanelPlacement.contentSize(floating: model.floating))
    model.configuringJev = step == 4
    if step == 2 {
      model.edit()
      model.manual = true
    }
    if step == 3 {
      model.editing = false
      let light = NSAppearance(named: .aqua)
      NSApp.appearance = light
      host.view.window?.appearance = light
      host.view.appearance = light
    }
    DispatchQueue.main.asyncAfter(deadline: .now() + 0.7) {
      let view = self.host.view

      view.layoutSubtreeIfNeeded()
      guard self.renderWindow != nil, !view.bounds.isEmpty,
        let rep = NSBitmapImageRep(
          bitmapDataPlanes: nil, pixelsWide: Int(view.bounds.width * 2),
          pixelsHigh: Int(view.bounds.height * 2), bitsPerSample: 8, samplesPerPixel: 4,
          hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0,
          bitsPerPixel: 0)
      else { exit(3) }
      rep.size = view.bounds.size
      view.effectiveAppearance.performAsCurrentDrawingAppearance {
        view.cacheDisplay(in: view.bounds, to: rep)
      }
      do {
        try rep.representation(using: .png, properties: [:])!.write(
          to: folder.appendingPathComponent(names[step] + ".png"))
      } catch {
        NSLog("%@", error.localizedDescription)
        exit(4)
      }
      if step + 1 == names.count { exit(0) }
      self.capture(folder, step: step + 1)
    }
  }
}

let app = NSApplication.shared
app.setActivationPolicy(.accessory)
let delegate = MenuController()
app.delegate = delegate
app.run()

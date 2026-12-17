import AppKit
import SwiftUI

final class MenuController: NSObject, NSApplicationDelegate, NSPopoverDelegate {
  let model = Dashboard()
  let pop = NSPopover()
  var item: NSStatusItem!
  var timer: Timer?
  var renderWindow: NSWindow?
  var host: NSHostingController<PopoverView>!
  private var drag: PanelDrag?
  private var mouseMonitor: Any?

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
    pop.contentViewController = host
    pop.contentSize = NSSize(width: 390, height: 578)
    pop.behavior = .transient
    pop.delegate = self
    model.refresh()
    timer = Timer.scheduledTimer(withTimeInterval: 2, repeats: true) { [weak self] _ in
      self?.model.refresh()
    }
    timer?.tolerance = 0.2
    if args.count == 3 && args[1] == "--capture" {
      model.open = true
      model.refresh(true)
      model.tab = model.current.initialTab
      pop.contentViewController = nil
      let screen = NSScreen.screens.max(by: { $0.backingScaleFactor < $1.backingScaleFactor })
      let panel = NSWindow(
        contentRect: NSRect(x: 120, y: 140, width: 390, height: 578), styleMask: .borderless,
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
    } else if args.contains("--show") {
      DispatchQueue.main.asyncAfter(deadline: .now() + 0.5) { self.show() }
    }
  }

  func show() {
    guard !pop.isDetached, !pop.isShown, let button = item.button else { return }
    model.open = true
    model.refresh(true)
    if !model.editing { model.tab = model.current.initialTab }
    pop.animates = !NSWorkspace.shared.accessibilityDisplayShouldReduceMotion
    pop.show(relativeTo: button.bounds, of: button, preferredEdge: .minY)
    pop.contentViewController?.view.window?.makeKey()
  }

  func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool
  {
    show()
    return false
  }

  @objc func toggle() {
    if pop.isShown || pop.isDetached { pop.performClose(nil) } else { show() }
  }

  func popoverShouldDetach(_ popover: NSPopover) -> Bool { true }

  func popoverDidShow(_ note: Notification) {
    guard mouseMonitor == nil else { return }
    mouseMonitor = NSEvent.addLocalMonitorForEvents(
      matching: [.leftMouseDown, .leftMouseDragged, .leftMouseUp]
    ) { [weak self] event in
      guard let self else { return event }
      return self.trackDrag(event)
    }
  }

  private func trackDrag(_ event: NSEvent) -> NSEvent? {
    if event.type == .leftMouseDown { drag = nil }
    guard let window = event.window, window === host.view.window else { return event }
    let point = event.locationInWindow
    if event.type == .leftMouseDown {
      if window.contentView?.hitTest(point) is DragSurface.Handle {
        drag = PanelDrag(origin: window.frame.origin, grab: point)
      } else if model.floating && !window.isKeyWindow {
        // Give SwiftUI controls the first click after working in another app.
        window.makeKey()
      }
    }
    guard drag != nil else { return event }

    if event.type == .leftMouseDragged {
      let pointer = window.convertPoint(toScreen: point)
      if let origin = drag?.position(at: pointer) {
        let frame = NSRect(origin: origin, size: window.frame.size)
        let screen = NSScreen.screens.first { $0.frame.contains(pointer) }
        window.setFrameOrigin(window.constrainFrameRect(frame, to: screen).origin)
      }
    } else if event.type == .leftMouseUp {
      drag = nil
    }

    // AppKit handles the initial tear-off. Once floating, only our grip moves the window.
    return model.floating ? nil : event
  }

  func popoverDidDetach(_ popover: NSPopover) {
    guard let window = host.view.window else { return }
    window.level = .floating
    window.hidesOnDeactivate = false
    // Make room for the native close button without moving the rest of the panel.
    withAnimation(popover.animates ? .easeOut(duration: 0.18) : nil) {
      model.floating = true
    }
  }

  func popoverDidClose(_ note: Notification) {
    if let mouseMonitor { NSEvent.removeMonitor(mouseMonitor) }
    mouseMonitor = nil
    drag = nil
    if model.floating { host.view.window?.orderOut(nil) }
    model.floating = false
    model.open = false
    if !model.applying { model.editing = false }
  }

  // Snapshot the real hosting view only. No desktop capture or fixture data.
  func capture(_ folder: URL, step: Int) {
    let names = ["overview", "tuning", "light"]
    if step == 1 {
      model.edit()
      model.manual = true
    }
    if step == 2 {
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
      if step == 2 { exit(0) }
      self.capture(folder, step: step + 1)
    }
  }
}

let app = NSApplication.shared
app.setActivationPolicy(.accessory)
let delegate = MenuController()
app.delegate = delegate
app.run()

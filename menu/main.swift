import AppKit
import SwiftUI

final class MenuController: NSObject, NSApplicationDelegate, NSPopoverDelegate {
  let model = Dashboard()
  let pop = NSPopover()
  var item: NSStatusItem!
  var timer: Timer?
  var renderWindow: NSWindow?
  var host: NSHostingController<PopoverView>!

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
    guard let button = item.button else { return }
    model.open = true
    model.refresh(true)
    if !model.editing { model.tab = model.current.initialTab }
    pop.show(relativeTo: button.bounds, of: button, preferredEdge: .minY)
    pop.contentViewController?.view.window?.makeKey()
  }

  func applicationShouldHandleReopen(_ sender: NSApplication, hasVisibleWindows flag: Bool) -> Bool
  {
    if !pop.isShown { show() }
    return true
  }

  @objc func toggle() {
    if pop.isShown { pop.performClose(nil) } else { show() }
  }

  func popoverDidClose(_ note: Notification) {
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

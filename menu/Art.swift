import AppKit

enum Art {
  static func glyph(_ size: CGFloat, _ color: NSColor) {
    let scale = size / 100
    let transform = NSAffineTransform()
    transform.scale(by: scale)
    transform.concat()
    color.setStroke()
    let ring = NSBezierPath()
    ring.appendArc(withCenter: NSPoint(x: 48, y: 52), radius: 39, startAngle: -38, endAngle: 322)
    ring.lineWidth = 10
    ring.stroke()
    func stroke(_ x: CGFloat, _ y: CGFloat, _ to: CGFloat, _ end: CGFloat, _ width: CGFloat) {
      let line = NSBezierPath()
      line.move(to: NSPoint(x: x, y: y))
      line.line(to: NSPoint(x: to, y: end))
      line.lineCapStyle = .round
      line.lineWidth = width
      line.stroke()
    }
    stroke(65, 34, 90, 9, 11)
    stroke(32, 63, 63, 63, 9)
    stroke(32, 44, 49, 44, 9)
  }

  static let status: NSImage = {
    let img = NSImage(size: NSSize(width: 18, height: 18), flipped: false) { rect in
      glyph(rect.width, .black)
      return true
    }
    img.isTemplate = true
    img.accessibilityDescription = "DevQ"
    return img
  }()

  static func icon(_ size: CGFloat) -> NSImage {
    NSImage(size: NSSize(width: size, height: size), flipped: false) { rect in
      let inside = rect.insetBy(dx: size * 0.085, dy: size * 0.085)
      let shape = NSBezierPath(roundedRect: inside, xRadius: size * 0.21, yRadius: size * 0.21)
      let gradient = NSGradient(colors: [
        NSColor(srgbRed: 0.72, green: 0.54, blue: 1, alpha: 1),
        NSColor(srgbRed: 0.49, green: 0.32, blue: 0.98, alpha: 1),
        NSColor(srgbRed: 0.29, green: 0.22, blue: 0.79, alpha: 1),
      ])!
      gradient.draw(in: shape, angle: -64)
      NSColor.white.withAlphaComponent(0.32).setStroke()
      shape.lineWidth = size * 0.012
      shape.stroke()
      let transform = NSAffineTransform()
      transform.translateX(by: size * 0.186, yBy: size * 0.186)
      transform.concat()
      glyph(size * 0.628, .white)
      return true
    }
  }

  static func makeIcons(in directory: URL) throws {
    for size in [16, 32, 128, 256, 512] {
      for scale in [1, 2] {
        let n = size * scale
        let rep = NSBitmapImageRep(
          bitmapDataPlanes: nil, pixelsWide: n, pixelsHigh: n, bitsPerSample: 8,
          samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB,
          bytesPerRow: 0, bitsPerPixel: 0)!
        NSGraphicsContext.saveGraphicsState()
        NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
        icon(CGFloat(n)).draw(in: NSRect(x: 0, y: 0, width: n, height: n))
        NSGraphicsContext.restoreGraphicsState()
        let name = "icon_\(size)x\(size)" + (scale == 2 ? "@2x" : "") + ".png"
        try rep.representation(using: .png, properties: [:])!.write(
          to: directory.appendingPathComponent(name))
      }
    }
  }
}

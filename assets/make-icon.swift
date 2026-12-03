// Renders the app icon (1024x1024 PNG): a gradient squircle with a branching worktree glyph.
import Cocoa

let size: CGFloat = 1024
let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: Int(size), pixelsHigh: Int(size), bitsPerSample: 8,
                           samplesPerPixel: 4, hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
NSGraphicsContext.saveGraphicsState()
NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
let ctx = NSGraphicsContext.current!.cgContext

// Apple's icon grid: 824pt squircle centred in the 1024 canvas, with a soft drop shadow.
let body = NSRect(x: 100, y: 100, width: 824, height: 824)
let squircle = NSBezierPath(roundedRect: body, xRadius: 185, yRadius: 185)
ctx.saveGState()
ctx.setShadow(offset: CGSize(width: 0, height: -14), blur: 34, color: NSColor.black.withAlphaComponent(0.35).cgColor)
NSColor.black.setFill(); squircle.fill()
ctx.restoreGState()

ctx.saveGState()
squircle.addClip()
let grad = NSGradient(colors: [NSColor(red: 0.36, green: 0.30, blue: 0.95, alpha: 1), NSColor(red: 0.10, green: 0.62, blue: 0.82, alpha: 1)],
                      atLocations: [0, 1], colorSpace: .deviceRGB)!
grad.draw(in: body, angle: -55)
// soft highlight
let gloss = NSGradient(colors: [NSColor.white.withAlphaComponent(0.22), NSColor.white.withAlphaComponent(0)])!
gloss.draw(in: NSRect(x: 100, y: 520, width: 824, height: 404), angle: -90)
ctx.restoreGState()

// Glyph: trunk with two branches ending in nodes (a tree of worktrees).
let white = NSColor.white
let lw: CGFloat = 46
func line(_ pts: [(CGFloat, CGFloat)], curve: Bool = false) {
    let p = NSBezierPath(); p.lineWidth = lw; p.lineCapStyle = .round; p.lineJoinStyle = .round
    p.move(to: NSPoint(x: pts[0].0, y: pts[0].1))
    if curve {
        p.curve(to: NSPoint(x: pts[1].0, y: pts[1].1), controlPoint1: NSPoint(x: pts[2].0, y: pts[2].1), controlPoint2: NSPoint(x: pts[3].0, y: pts[3].1))
    } else { for q in pts.dropFirst() { p.line(to: NSPoint(x: q.0, y: q.1)) } }
    white.setStroke(); p.stroke()
}
let trunkX: CGFloat = 372
line([(trunkX, 290), (trunkX, 735)])
line([(trunkX, 440), (655, 640), (trunkX, 600), (480, 640)], curve: true)   // upper branch
line([(trunkX, 290), (655, 290)])   // lower branch
func node(_ x: CGFloat, _ y: CGFloat, filled: Bool) {
    let r: CGFloat = 62
    let c = NSBezierPath(ovalIn: NSRect(x: x - r, y: y - r, width: r * 2, height: r * 2))
    NSColor(red: 0.23, green: 0.30, blue: 0.80, alpha: 1).setFill(); c.fill()
    c.lineWidth = lw * 0.8; white.setStroke(); c.stroke()
    if filled { let d = NSBezierPath(ovalIn: NSRect(x: x - 20, y: y - 20, width: 40, height: 40)); white.setFill(); d.fill() }
}
node(trunkX, 735, filled: true)
node(trunkX, 290, filled: false)
node(655, 640, filled: true)
node(655, 290, filled: false)

NSGraphicsContext.restoreGraphicsState()
try! rep.representation(using: .png, properties: [:])!.write(to: URL(fileURLWithPath: CommandLine.arguments[1]))

// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// Draws the app's icon, a P and a D sharing one stem: icon OUT.iconset

import AppKit

func color(_ hex: Int) -> NSColor {
    NSColor(srgbRed: CGFloat(hex >> 16) / 255, green: CGFloat(hex >> 8 & 255) / 255, blue: CGFloat(hex & 255) / 255, alpha: 1)
}

guard CommandLine.arguments.count == 2 else { exit(1) }
let out = URL(filePath: CommandLine.arguments[1])
try FileManager.default.createDirectory(at: out, withIntermediateDirectories: true)

func draw(_ side: Int) -> Data {
    let s = CGFloat(side)
    let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: side, pixelsHigh: side, bitsPerSample: 8, samplesPerPixel: 4,
                               hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
    NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
    func at(_ x: CGFloat, _ y: CGFloat) -> NSPoint { NSPoint(x: x * s, y: y * s) }

    let plate = NSBezierPath(roundedRect: NSRect(x: s * 0.098, y: s * 0.098, width: s * 0.804, height: s * 0.804), xRadius: s * 0.18, yRadius: s * 0.18)
    NSGradient(starting: color(0x3C63D9), ending: color(0x101943))!.draw(in: plate, angle: -90)

    func stroke(_ path: NSBezierPath, _ ink: NSColor) {
        path.lineWidth = s * (side <= 32 ? 0.085 : 0.07)
        path.lineCapStyle = .round
        path.lineJoinStyle = .round
        ink.setStroke()
        path.stroke()
    }
    // the D: the whole height, bowed to the right
    let d = NSBezierPath()
    d.move(to: at(0.33, 0.71))
    d.line(to: at(0.46, 0.71))
    d.appendArc(withCenter: at(0.46, 0.5), radius: s * 0.21, startAngle: 90, endAngle: -90, clockwise: true)
    d.line(to: at(0.33, 0.29))
    stroke(d, color(0xFFB34D))
    // the P: the stem and a smaller bowl inside it
    let p = NSBezierPath()
    p.move(to: at(0.33, 0.29))
    p.line(to: at(0.33, 0.71))
    p.line(to: at(0.44, 0.71))
    p.appendArc(withCenter: at(0.44, 0.61), radius: s * 0.1, startAngle: 90, endAngle: -90, clockwise: true)
    p.line(to: at(0.33, 0.51))
    stroke(p, .white)
    NSGraphicsContext.current!.flushGraphics()
    return rep.representation(using: .png, properties: [:])!
}

for points in [16, 32, 128, 256, 512] {
    try draw(points).write(to: out.appending(path: "icon_\(points)x\(points).png"))
    try draw(points * 2).write(to: out.appending(path: "icon_\(points)x\(points)@2x.png"))
}

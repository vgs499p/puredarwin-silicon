// Copyright (c) 2026 The PureDarwin Project, SPDX-License-Identifier: MPL-2.0 OR BSD-2-Clause
// Draws the app's icon: swift icon.swift OUT.iconset

import AppKit

let out = URL(filePath: CommandLine.arguments[1])
try FileManager.default.createDirectory(at: out, withIntermediateDirectories: true)
for points in [16, 32, 128, 256, 512] {
    for scale in [1, 2] {
        let side = points * scale, s = CGFloat(side)
        let rep = NSBitmapImageRep(bitmapDataPlanes: nil, pixelsWide: side, pixelsHigh: side, bitsPerSample: 8, samplesPerPixel: 4,
                                   hasAlpha: true, isPlanar: false, colorSpaceName: .deviceRGB, bytesPerRow: 0, bitsPerPixel: 0)!
        NSGraphicsContext.current = NSGraphicsContext(bitmapImageRep: rep)
        let plate = NSBezierPath(roundedRect: NSRect(x: s * 0.1, y: s * 0.1, width: s * 0.8, height: s * 0.8), xRadius: s * 0.18, yRadius: s * 0.18)
        NSGradient(starting: NSColor(red: 0.36, green: 0.55, blue: 0.95, alpha: 1), ending: NSColor(red: 0.13, green: 0.18, blue: 0.45, alpha: 1))!
            .draw(in: plate, angle: -90)
        let hexagon = NSBezierPath()
        for i in 0..<6 {
            let a = CGFloat(i) * .pi / 3 + .pi / 6, p = NSPoint(x: s / 2 + s * 0.24 * cos(a), y: s / 2 + s * 0.24 * sin(a))
            if i == 0 { hexagon.move(to: p) } else { hexagon.line(to: p) }
        }
        hexagon.close()
        hexagon.lineWidth = s * 0.05
        hexagon.lineJoinStyle = .round
        NSColor.white.setStroke()
        hexagon.stroke()
        NSGraphicsContext.current?.flushGraphics()
        let name = "icon_\(points)x\(points)\(scale == 2 ? "@2x" : "").png"
        try rep.representation(using: .png, properties: [:])!.write(to: out.appending(path: name))
    }
}

#!/usr/bin/env swift
// Draws the app icon: a clay sphere, smooth on the left (the sculpt) and
// carrying a quad wireframe on the right (the retopologised mesh).
//
//   swift scripts/make-icon.swift shell-ipad/Cruth/Assets.xcassets/AppIcon.appiconset/icon-1024.png
//
// SPDX-License-Identifier: MIT
import CoreGraphics
import Foundation
import ImageIO
import UniformTypeIdentifiers

let size = 1024
let output = CommandLine.arguments.count > 1 ? CommandLine.arguments[1] : "icon-1024.png"
let space = CGColorSpace(name: CGColorSpace.sRGB)!
let context = CGContext(data: nil, width: size, height: size, bitsPerComponent: 8, bytesPerRow: 0,
                        space: space, bitmapInfo: CGImageAlphaInfo.noneSkipLast.rawValue)!

func color(_ r: CGFloat, _ g: CGFloat, _ b: CGFloat, _ a: CGFloat = 1) -> CGColor {
    CGColor(colorSpace: space, components: [r, g, b, a])!
}
func gradient(_ stops: [(CGFloat, CGColor)]) -> CGGradient {
    CGGradient(colorsSpace: space, colors: stops.map(\.1) as CFArray, locations: stops.map(\.0))!
}

// Background: the viewport's dark slate, a little lighter at the top.
context.drawLinearGradient(gradient([(0, color(0.13, 0.15, 0.20)), (1, color(0.05, 0.06, 0.08))]),
                           start: CGPoint(x: 0, y: size), end: CGPoint(x: 0, y: 0), options: [])

let centre = CGPoint(x: 512, y: 500)
let radius: CGFloat = 345
let sphere = CGRect(x: centre.x - radius, y: centre.y - radius, width: 2 * radius, height: 2 * radius)

// Soft contact shadow under the sphere.
context.saveGState()
context.setShadow(offset: CGSize(width: 0, height: -34), blur: 70, color: color(0, 0, 0, 0.55))
context.setFillColor(color(0.2, 0.15, 0.13))
context.fillEllipse(in: sphere.insetBy(dx: 8, dy: 8))
context.restoreGState()

// Clay body: key light from the upper left, as in the app's Lit mode.
context.saveGState()
context.addEllipse(in: sphere)
context.clip()
let light = CGPoint(x: centre.x - radius * 0.38, y: centre.y + radius * 0.42)
context.drawRadialGradient(
    gradient([(0, color(0.97, 0.85, 0.76)), (0.35, color(0.80, 0.65, 0.56)),
              (0.75, color(0.50, 0.38, 0.33)), (1, color(0.22, 0.16, 0.15))]),
    startCenter: light, startRadius: 0, endCenter: centre, endRadius: radius * 1.12,
    options: [.drawsAfterEndLocation])

// Quad wireframe on the right: latitude and longitude lines of a tilted
// sphere, fading in across the middle so the two halves read as one object.
let tiltX = 22.0 * Double.pi / 180, tiltY = -28.0 * Double.pi / 180
func project(lat: Double, lon: Double) -> (point: CGPoint, depth: Double, side: Double) {
    var x = cos(lat) * cos(lon), y = sin(lat), z = cos(lat) * sin(lon)
    (x, z) = (x * cos(tiltY) + z * sin(tiltY), -x * sin(tiltY) + z * cos(tiltY))
    (y, z) = (y * cos(tiltX) - z * sin(tiltX), y * sin(tiltX) + z * cos(tiltX))
    return (CGPoint(x: centre.x + CGFloat(x) * radius, y: centre.y + CGFloat(y) * radius), z, x)
}
func stroke(from a: (lat: Double, lon: Double), to b: (lat: Double, lon: Double)) {
    let p = project(lat: a.lat, lon: a.lon), q = project(lat: b.lat, lon: b.lon)
    guard p.depth > 0, q.depth > 0, max(p.side, q.side) > -0.15 else { return }  // front, right of the fade
    let facing = min(p.depth, q.depth)  // thinner towards the silhouette, like real lines
    context.setLineWidth(3.2 + 4.2 * CGFloat(facing))
    context.move(to: p.point)
    context.addLine(to: q.point)
    context.strokePath()
}
// Lines are drawn opaque into a layer, so the short segments do not show where
// they overlap; the layer then fades in across the middle and is blended once.
context.saveGState()
context.setAlpha(0.78)
context.beginTransparencyLayer(auxiliaryInfo: nil)
context.setStrokeColor(color(0.13, 0.09, 0.08))
context.setLineCap(.round)
let rings = 9, spokes = 16, steps = 48
for ring in 1..<rings {
    let lat = -Double.pi / 2 + Double.pi * Double(ring) / Double(rings)
    for s in 0..<(spokes * steps / 4) {
        let a = 2 * Double.pi * Double(s) / Double(spokes * steps / 4)
        let b = 2 * Double.pi * Double(s + 1) / Double(spokes * steps / 4)
        stroke(from: (lat, a), to: (lat, b))
    }
}
for spoke in 0..<spokes {
    let lon = 2 * Double.pi * Double(spoke) / Double(spokes)
    // Stop one ring short of each pole, where a quad sphere has no fan.
    let low = -Double.pi / 2 + Double.pi / Double(rings), high = Double.pi / 2 - Double.pi / Double(rings)
    for s in 0..<steps {
        let a = low + (high - low) * Double(s) / Double(steps)
        let b = low + (high - low) * Double(s + 1) / Double(steps)
        stroke(from: (a, lon), to: (b, lon))
    }
}
context.setBlendMode(.destinationIn)
context.drawLinearGradient(gradient([(0, color(0, 0, 0, 0)), (1, color(0, 0, 0, 1))]),
                           start: CGPoint(x: centre.x - radius * 0.12, y: 0),
                           end: CGPoint(x: centre.x + radius * 0.18, y: 0),
                           options: [.drawsBeforeStartLocation, .drawsAfterEndLocation])
context.endTransparencyLayer()
context.restoreGState()

// Rim light on the lower right edge.
context.drawRadialGradient(
    gradient([(0, color(1, 1, 1, 0)), (0.93, color(1, 1, 1, 0)), (1, color(0.75, 0.82, 1, 0.30))]),
    startCenter: CGPoint(x: centre.x - 26, y: centre.y + 22), startRadius: 0,
    endCenter: CGPoint(x: centre.x - 26, y: centre.y + 22), endRadius: radius * 1.09, options: [])
context.restoreGState()

let url = URL(fileURLWithPath: output)
let destination = CGImageDestinationCreateWithURL(url as CFURL, UTType.png.identifier as CFString, 1, nil)!
CGImageDestinationAddImage(destination, context.makeImage()!, nil)
guard CGImageDestinationFinalize(destination) else { fatalError("could not write \(output)") }
print("wrote \(output)")

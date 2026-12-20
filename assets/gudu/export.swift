// Render the editable SVG with AppKit and pack little-endian RGB565 plus straight alpha.
import AppKit
import Foundation

struct Point: Decodable {
    let x: Int
    let y: Int

    init(_ x: Int, _ y: Int) {
        self.x = x
        self.y = y
    }

    init(from decoder: Decoder) throws {
        var values = try decoder.unkeyedContainer()
        x = try values.decode(Int.self)
        y = try values.decode(Int.self)
    }

    func scaled(to side: Int, from canvas: Int) -> Point {
        Point(x * side / canvas, y * side / canvas)
    }
}

struct Tier: Decodable {
    let minimum_fill: Int
    let eye: [Point]
    let brow: [Point]
    let cheek: [Point]
    let mouth: Point
    let hand: [Point]
    let foot: [Point]
    let feature_scale: Double
}

struct Design: Decodable {
    let canvas: Int
    let ground: Point
    let shadow: [Int]
    let tiers: [String: Tier]
}

struct Sprite {
    let width: Int
    let height: Int
    let x: Int
    let y: Int
    let rgba: [UInt8]

    var rgb565a: [UInt8] {
        var result: [UInt8] = []
        result.reserveCapacity(width * height * 3)
        for index in stride(from: 0, to: rgba.count, by: 4) {
            let r = UInt16(rgba[index] >> 3)
            let g = UInt16(rgba[index + 1] >> 2)
            let b = UInt16(rgba[index + 2] >> 3)
            let pixel = (r << 11) | (g << 5) | b
            result.append(UInt8(truncatingIfNeeded: pixel))
            result.append(UInt8(pixel >> 8))
            result.append(rgba[index + 3])
        }
        return result
    }
}

enum ExportError: Error {
    case invalid(String)
}

let resourceRoot = URL(fileURLWithPath: #filePath).deletingLastPathComponent()
let firmwareRoot = resourceRoot.deletingLastPathComponent().deletingLastPathComponent()
    .appendingPathComponent("ESP32-S3-Touch-LCD-2.8-Test/main/ui", isDirectory: true)
let design = try JSONDecoder().decode(Design.self, from: Data(contentsOf: resourceRoot.appendingPathComponent("anchors.json")))
let source = try XMLDocument(contentsOf: resourceRoot.appendingPathComponent("gudu.svg"), options: [.nodePreserveAll])
let definitions = try source.nodes(forXPath: "//*[local-name()='defs']").first!.xmlString
let tiers = design.tiers.sorted { $0.value.minimum_fill < $1.value.minimum_fill }
let sizes = [144, 112, 47]
let smallSide = 47
let parts = ["eye_open", "eye_closed", "eye_happy", "brow", "cheek",
             "mouth_smile", "mouth_concern", "mouth_happy", "hand", "hand_tucked", "foot"]
let mirrored: Set<String> = ["eye_open", "eye_closed", "eye_happy", "brow", "hand", "hand_tucked", "foot"]
let previewParts: Set<String> = ["eye_open", "eye_closed", "cheek", "mouth_smile", "hand", "foot"]
let colorSpace = CGColorSpace(name: CGColorSpace.sRGB)!
let bitmapInfo = CGImageAlphaInfo.premultipliedLast.rawValue | CGBitmapInfo.byteOrder32Big.rawValue
let samples = 3

/// Rasterize a named group, then trim to nonzero alpha and return its offset from the anchor.
func raster(group id: String, width: Int, anchor: Point, scale: Double, flip: Bool = false) throws -> Sprite {
    guard let shape = try source.nodes(forXPath: "//*[@id='\(id)']").first?.xmlString else {
        throw ExportError.invalid("Missing SVG group \(id)")
    }
    let sx = flip ? -scale : scale
    let svg = """
    <svg xmlns="http://www.w3.org/2000/svg" width="\(width)" height="\(width)" viewBox="0 0 \(width) \(width)">
      \(definitions)
      <g transform="translate(\(anchor.x) \(anchor.y)) scale(\(sx) \(scale))">\(shape)</g>
    </svg>
    """
    let pixelWidth = width * samples
    guard let image = NSImage(data: Data(svg.utf8)),
          let context = CGContext(data: nil, width: pixelWidth, height: pixelWidth, bitsPerComponent: 8,
                                  bytesPerRow: pixelWidth * 4, space: colorSpace, bitmapInfo: bitmapInfo) else {
        throw ExportError.invalid("Can't rasterize \(id)")
    }
    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(cgContext: context, flipped: false)
    image.draw(in: CGRect(x: 0, y: 0, width: pixelWidth, height: pixelWidth),
               from: .zero, operation: .copy, fraction: 1)
    NSGraphicsContext.restoreGraphicsState()
    let pixels = context.data!.assumingMemoryBound(to: UInt8.self)
    var rgba = [UInt8](repeating: 0, count: width * width * 4)
    var left = width
    var right = 0
    var top = width
    var bottom = 0

    for y in 0..<width {
        for x in 0..<width {
            var red = 0
            var green = 0
            var blue = 0
            var alpha = 0
            for dy in 0..<samples {
                for dx in 0..<samples {
                    let at = ((y * samples + dy) * pixelWidth + x * samples + dx) * 4
                    red += Int(pixels[at])
                    green += Int(pixels[at + 1])
                    blue += Int(pixels[at + 2])
                    alpha += Int(pixels[at + 3])
                }
            }
            let sampleCount = samples * samples
            let averagedAlpha = (alpha + sampleCount / 2) / sampleCount
            guard averagedAlpha > 0 else { continue }
            let at = (y * width + x) * 4
            rgba[at] = UInt8(clamping: (red * 255 + alpha / 2) / alpha)
            rgba[at + 1] = UInt8(clamping: (green * 255 + alpha / 2) / alpha)
            rgba[at + 2] = UInt8(clamping: (blue * 255 + alpha / 2) / alpha)
            rgba[at + 3] = UInt8(averagedAlpha)
            left = min(left, x)
            right = max(right, x + 1)
            top = min(top, y)
            bottom = max(bottom, y + 1)
        }
    }
    guard left > 0, right < width, top > 0, bottom < width, right > left, bottom > top else {
        throw ExportError.invalid("Empty or clipped group \(id) in \(width) × \(width) canvas")
    }
    var cropped: [UInt8] = []
    cropped.reserveCapacity((right - left) * (bottom - top) * 4)
    for y in top..<bottom {
        cropped.append(contentsOf: rgba[((y * width + left) * 4)..<((y * width + right) * 4)])
    }
    return Sprite(width: right - left, height: bottom - top, x: left - anchor.x, y: top - anchor.y, rgba: cropped)
}

func save(_ text: String, as file: String, in directory: URL = resourceRoot) throws {
    try text.write(to: directory.appendingPathComponent(file), atomically: true, encoding: .utf8)
}

let header = """
/** @file
 * @brief Flash-resident Gudu sprite descriptors and per-tier attachment points.
 * @note Generated by assets/gudu/export.swift. Edit gudu.svg and anchors.json.
 */
#pragma once

#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    lv_img_dsc_t image;
    int8_t x;
    int8_t y;
} gudu_sprite_t;

typedef struct {
    int16_t x;
    int16_t y;
} gudu_point_t;

typedef struct {
    const gudu_sprite_t *body;
    const gudu_sprite_t *eye_open[2];
    const gudu_sprite_t *eye_closed[2];
    const gudu_sprite_t *eye_happy[2];
    const gudu_sprite_t *brow[2];
    const gudu_sprite_t *cheek;
    const gudu_sprite_t *mouth_smile;
    const gudu_sprite_t *mouth_concern;
    const gudu_sprite_t *mouth_happy;
    const gudu_sprite_t *hand[2];
    const gudu_sprite_t *hand_tucked[2];
    const gudu_sprite_t *foot[2];
    gudu_point_t eye_at[2];
    gudu_point_t brow_at[2];
    gudu_point_t cheek_at[2];
    gudu_point_t mouth_at;
    gudu_point_t hand_at[2];
    gudu_point_t foot_at[2];
    uint8_t minimum_fill;
} gudu_art_tier_t;

typedef struct {
    const gudu_art_tier_t *tiers;
    uint8_t tier_count;
    gudu_point_t ground;
    lv_area_t shadow;
} gudu_art_t;

extern const gudu_art_t gudu_art_144;
extern const gudu_art_t gudu_art_112;
extern const gudu_art_t gudu_art_47;

#ifdef __cplusplus
}
#endif

"""
var c = """
/** @file
 * @brief Alpha sprites and pose anchors for Gudu on RGB565 LVGL 8.3 displays.
 * @note Generated by assets/gudu/export.swift. Edit gudu.svg and anchors.json.
 * @note Gudu artwork pixels (c) 2026 Lin-Drives, CC BY 4.0. See assets/gudu/LICENSE.
 */
#include "gudu_assets.h"

#if LV_COLOR_DEPTH != 16 || LV_COLOR_16_SWAP
#error "Gudu sprites require unswapped RGB565."
#endif


"""
var uniqueData: [[UInt8]: String] = [:]
var rasters: [String: Sprite] = [:]
var pixelBytes = 0
var descriptorCount = 0

/// Emit a descriptor at any offset, sharing identical pixel arrays across tiers when possible.
func emitSprite(_ sprite: Sprite, named key: String) {
    let packed = sprite.rgb565a
    let dataName: String
    if let existing = uniqueData[packed] {
        dataName = existing
    } else {
        dataName = key + "_pixels"
        uniqueData[packed] = dataName
        pixelBytes += packed.count
        c += "static const uint8_t \(dataName)[] = {\n"
        for start in stride(from: 0, to: packed.count, by: 18) {
            let row = packed[start..<min(start + 18, packed.count)]
            c += "    " + row.map { String(format: "0x%02x,", $0) }.joined(separator: " ") + "\n"
        }
        c += "};\n"
    }
    descriptorCount += 1
    rasters[key] = sprite
    c += """
    static const gudu_sprite_t \(key) = {
        .image = {
            .header = { .cf = LV_IMG_CF_TRUE_COLOR_ALPHA, .w = \(sprite.width), .h = \(sprite.height) },
            .data_size = sizeof(\(dataName)),
            .data = \(dataName),
        },
        .x = \(sprite.x),
        .y = \(sprite.y),
    };

    """
}

func key(_ side: Int, _ tier: String, _ part: String, _ right: Bool = false) -> String {
    "s\(side)_\(tier)_\(part)\(right ? "_r" : "")"
}

func cPoint(_ point: Point, _ size: Int) -> String {
    let pt = point.scaled(to: size, from: design.canvas)
    return "{ \(pt.x), \(pt.y) }"
}

for size in sizes {
    let exported = size == smallSide ? tiers.filter { $0.key == "daily" } : tiers
    let scale = Double(size) / Double(design.canvas)
    let partCanvas = 40
    for (name, tier) in exported {
        let ground = design.ground.scaled(to: size, from: design.canvas)
        let body = try raster(group: "body_\(name)", width: size, anchor: ground, scale: scale)
        emitSprite(body, named: key(size, name, "body"))
        for part in parts where size != smallSide || previewParts.contains(part) {
            let usesFixedFooting = part == "hand" || part == "hand_tucked" || part == "foot"
            let featureScale = usesFixedFooting ? 1 : tier.feature_scale
            let anchor = Point(partCanvas / 2, partCanvas / 2)
            emitSprite(try raster(group: part, width: partCanvas, anchor: anchor, scale: scale * featureScale),
                       named: key(size, name, part))
            if mirrored.contains(part) {
                emitSprite(try raster(group: part, width: partCanvas, anchor: anchor, scale: scale * featureScale, flip: true),
                           named: key(size, name, part, true))
            }
        }
    }

    c += "static const gudu_art_tier_t tiers_\(size)[] = {\n"
    for (name, tier) in exported {
        c += "    {\n        .body = &\(key(size, name, "body")),\n"
        for part in parts where size != smallSide || previewParts.contains(part) {
            let left = key(size, name, part)
            let field = mirrored.contains(part) ? "{ &\(left), &\(key(size, name, part, true)) }" : "&\(left)"
            c += "        .\(part) = \(field),\n"
        }
        for (name, points) in [("eye", tier.eye), ("brow", tier.brow), ("cheek", tier.cheek),
                               ("hand", tier.hand), ("foot", tier.foot)] {
            let positions = points.map { cPoint($0, size) }.joined(separator: ", ")
            c += "        .\(name)_at = { \(positions) },\n"
        }
        c += "        .mouth_at = \(cPoint(tier.mouth, size)),\n"
        c += "        .minimum_fill = \(tier.minimum_fill),\n"
        c += "    },\n"
    }
    let shadow = design.shadow
    let start = Point(shadow[0], shadow[1]).scaled(to: size, from: design.canvas)
    let end = Point(shadow[0] + shadow[2], shadow[1] + shadow[3]).scaled(to: size, from: design.canvas)
    c += """
    };
    const gudu_art_t gudu_art_\(size) = {
        .tiers = tiers_\(size),
        .tier_count = sizeof(tiers_\(size)) / sizeof(tiers_\(size)[0]),
        .ground = \(cPoint(design.ground, size)),
        .shadow = { .x1 = \(start.x), .y1 = \(start.y), .x2 = \(end.x - 1), .y2 = \(end.y - 1) },
    };

    """
}

let spriteIndexEstimate = pixelBytes + 32 * descriptorCount + 112 * 9 + 24 * sizes.count
guard spriteIndexEstimate <= 384 * 1024 else {
    throw ExportError.invalid("Artwork exceeds the 384 KiB Flash budget")
}
let reference = Sprite(width: 2, height: 1, x: 0, y: 0,
                       rgba: [255, 0, 0, 128, 0, 255, 0, 255])
guard reference.rgb565a == [0x00, 0xf8, 0x80, 0xe0, 0x07, 0xff] else {
    throw ExportError.invalid("RGB565A byte order test failed")
}
for (name, sprite) in rasters {
    guard sprite.rgba.count == sprite.width * sprite.height * 4,
          stride(from: 3, to: sprite.rgba.count, by: 4).contains(where: { (1...254).contains(sprite.rgba[$0]) }) else {
        throw ExportError.invalid("\(name) is missing antialiased alpha")
    }
}

try save(header, as: "gudu_assets.h", in: firmwareRoot)
try save(c, as: "gudu_assets.c", in: firmwareRoot)

/// Make a review sheet from the same trimmed RGBA sprites used to pack RGB565A.
func makePreview() throws {
    let width = 736
    let height = 656
    guard let context = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8,
                                  bytesPerRow: width * 4, space: colorSpace, bitmapInfo: bitmapInfo) else {
        throw ExportError.invalid("Can't create the preview canvas")
    }
    let navy = NSColor(srgbRed: 0.055, green: 0.09, blue: 0.20, alpha: 1)
    let blue = NSColor(srgbRed: 0.23, green: 0.36, blue: 0.48, alpha: 1)
    let pale = NSColor(srgbRed: 0.92, green: 0.97, blue: 0.99, alpha: 1)
    let groundColor = NSColor(srgbRed: 0.73, green: 0.86, blue: 0.92, alpha: 1)
    let white = NSColor.white

    func rect(_ x: Int, _ y: Int, _ w: Int, _ h: Int) -> CGRect {
        CGRect(x: x, y: height - y - h, width: w, height: h)
    }
    func fill(_ x: Int, _ y: Int, _ w: Int, _ h: Int, _ color: NSColor) {
        context.setFillColor(color.cgColor)
        context.fill(rect(x, y, w, h))
    }
    func label(_ title: String, _ x: Int, _ y: Int, _ size: CGFloat,
               color: NSColor = .black, centered: Bool = false, bold: Bool = false) {
        let text = NSAttributedString(string: title, attributes: [
            .font: NSFont.systemFont(ofSize: size, weight: bold ? .semibold : .regular),
            .foregroundColor: color,
        ])
        let extent = text.size()
        text.draw(at: CGPoint(x: CGFloat(x) - (centered ? extent.width / 2 : 0),
                              y: CGFloat(height - y) - extent.height))
    }
    func actor(_ name: String, _ x: Int, _ y: Int, side: Int = 144,
               face: String = "smile", lift: Int = 0, breath: Int = 0, nod: Int = 0) {
        let tier = design.tiers[name]!
        func sprite(_ part: String, _ at: Point, _ dx: Int = 0, _ dy: Int = 0, _ right: Bool = false) {
            let sprite = rasters[key(side, name, part, right)]!
            let pt = at.scaled(to: side, from: design.canvas)
            let px = x + pt.x + sprite.x + dx * side / 144
            let py = y + pt.y + sprite.y + dy * side / 144
            let info = CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue)
            let provider = CGDataProvider(data: Data(sprite.rgba) as CFData)!
            let image = CGImage(width: sprite.width, height: sprite.height, bitsPerComponent: 8, bitsPerPixel: 32,
                                bytesPerRow: sprite.width * 4, space: colorSpace, bitmapInfo: info,
                                provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
            context.draw(image, in: rect(px, py, sprite.width, sprite.height))
        }

        let shift = -lift - breath + nod / 2
        let tuck = nod >= 6
        let happy = face == "happy"
        let close = face == "blink" || face == "nod"
        if side > smallSide {
            let shadow = design.shadow.map { $0 * side / design.canvas }
            context.setFillColor(groundColor.cgColor)
            context.fillEllipse(in: rect(x + shadow[0] + lift / 4, y + shadow[1],
                                        shadow[2] - lift / 2, shadow[3]))
        }

        for i in 0..<2 {
            sprite("foot", tier.foot[i], 0, -lift, i == 1)
            if !tuck {
                let armY = happy ? -6 : 0
                sprite("hand", tier.hand[i], 0, shift + armY, i == 1)
            }
        }
        sprite("body", design.ground, 0, shift)
        let faceY = shift + (nod + 1) / 2
        for i in 0..<2 {
            let eye = happy ? "eye_happy" : close || (face == "wink" && i == 1) ? "eye_closed" : "eye_open"
            sprite(eye, tier.eye[i], 0, faceY + (eye == "eye_closed" ? 1 : 0), i == 1)
            sprite("cheek", tier.cheek[i], 0, faceY)
            if face == "concern" {
                sprite("brow", tier.brow[i], 0, faceY, i == 1)
            }
            if tuck {
                let dx = i == 0 ? 18 : -18
                let dy = min(shift + 7, tier.foot[i].y - tier.hand[i].y - 11)
                sprite("hand_tucked", tier.hand[i], dx, dy, i == 1)
            }
        }
        let mouth = happy ? "mouth_happy" : face == "concern" ? "mouth_concern" : "mouth_smile"
        sprite(mouth, tier.mouth, 0, faceY)
    }

    NSGraphicsContext.saveGraphicsState()
    NSGraphicsContext.current = NSGraphicsContext(cgContext: context, flipped: false)

    fill(0, 0, width, height, white)
    label("咕嘟", 25, 19, 29, color: navy, bold: true)
    label("ESP32-S3 角色素材 · 实际像素尺寸", 112, 32, 14, color: blue)
    label("四档体型", 25, 72, 16, color: navy, bold: true)
    fill(19, 100, 698, 151, pale)
    let names = ["full", "daily", "low", "flat"]
    let tierLabels = ["饱满", "日常", "微瘪", "软趴趴"]
    for i in 0..<4 {
        let x = 47 + i * 166
        actor(names[i], x, 94)
        label(tierLabels[i], x + 72, 229, 13, color: navy, centered: true)
    }

    label("表情与动作", 25, 270, 16, color: navy, bold: true)
    let motion = [
        ("daily", "blink", 0, 0, "陪伴 · 眨眼"),
        ("daily", "nod", 0, 12, "推迟 · 320 ms"),
        ("flat", "smile", 0, 0, "确认 · 0 ms"),
        ("full", "happy", 19, 0, "确认 · 650 ms"),
    ]
    fill(19, 298, 698, 157, pale)
    for (i, item) in motion.enumerated() {
        let x = 47 + i * 166
        actor(item.0, x, 297, face: item.1, lift: item.2, nod: item.3)
        label(item.4, x + 72, 437, 13, color: navy, centered: true)
    }

    label("小尺寸与透明边缘", 25, 466, 16, color: navy, bold: true)
    fill(19, 492, 349, 150, pale)
    fill(368, 492, 349, 150, navy)
    actor("daily", 55, 489, side: 112)
    actor("daily", 230, 549, side: 47, face: "wink")
    actor("full", 471, 484)
    label("操作页 · 112 px", 111, 606, 13, color: navy, centered: true)
    label("设置预览 · 47 px", 253, 606, 13, color: navy, centered: true)
    label("144 px · 深色底", 543, 621, 13, color: white, centered: true)
    NSGraphicsContext.restoreGraphicsState()
    guard let image = context.makeImage(),
          let png = NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:]) else {
        throw ExportError.invalid("Can't encode the preview")
    }
    try png.write(to: resourceRoot.appendingPathComponent("preview.png"), options: .atomic)
}

try makePreview()

func xy(_ point: Point) -> String {
    "(\(point.x), \(point.y))"
}
func pair(_ points: [Point]) -> String {
    points.map(xy).joined(separator: " / ")
}
var table = """
# 咕嘟挂点表

坐标原点在 144 × 144 角色框左上，右、下为正。脚底基点 \(xy(design.ground))。左右以观众视角为准。

| 体型 | 充盈下限 | 左右眼 | 左右眉 | 左右腮红 | 嘴 | 左右手 | 左右脚 |
| --- | ---: | --- | --- | --- | --- | --- | --- |
""" + "\n"
let title = ["flat": "软趴趴", "low": "微瘪", "daily": "日常", "full": "饱满"]
for (name, tier) in tiers {
    table += "| \(title[name]!) | \(tier.minimum_fill) | \(pair(tier.eye)) | \(pair(tier.brow)) | \(pair(tier.cheek)) | \(xy(tier.mouth)) | \(pair(tier.hand)) | \(pair(tier.foot)) |\n"
}
table += """

缩小到 112 或 47 px 时，挂点取 floor(坐标 × 边长 / 144)。像素图裁掉全透明边，描述符的 x、y 记录裁剪后左上角相对局部挂点的有符号偏移。绘制位置等于角色框原点、挂点、裁剪偏移和动作偏移之和。

| 角色框边长 | 体型 | 四肢静止时不含投影的联合像素边界 |
| --- | --- | --- |
""" + "\n"
for size in sizes {
    for (name, tier) in tiers where size != smallSide || name == "daily" {
        let items = [("body", design.ground, false),
                     ("hand", tier.hand[0], false), ("hand", tier.hand[1], true),
                     ("foot", tier.foot[0], false), ("foot", tier.foot[1], true)]
        let bounds = items.map { item in
            let pixels = rasters[key(size, name, item.0, item.2)]!
            let pt = item.1.scaled(to: size, from: design.canvas)
            let x = pt.x + pixels.x
            let y = pt.y + pixels.y
            return (x, y, x + pixels.width, y + pixels.height)
        }
        let left = bounds.map { $0.0 }.min()!
        let top = bounds.map { $0.1 }.min()!
        let right = bounds.map { $0.2 }.max()!
        let bottom = bounds.map { $0.3 }.max()!
        table += "| \(size) px | \(title[name]!) | [\(left), \(right)) × [\(top), \(bottom)) |\n"
    }
}
table += """

像素数组共 **\(pixelBytes) B**。\(descriptorCount) 个描述符及姿态表按保守尺寸估算后共不超过 **\(spriteIndexEstimate) B**，实际链接尺寸以 map 为准。

"""
try save(table, as: "anchors.md")

if CommandLine.arguments.count == 3 && CommandLine.arguments[1] == "--rgba-dir" {
    let directory = URL(fileURLWithPath: CommandLine.arguments[2], isDirectory: true)
    try FileManager.default.createDirectory(at: directory, withIntermediateDirectories: true)
    for name in rasters.keys.sorted() {
        let sprite = rasters[name]!
        let provider = CGDataProvider(data: Data(sprite.rgba) as CFData)!
        let bitmap = CGBitmapInfo(rawValue: CGImageAlphaInfo.last.rawValue)
        let image = CGImage(width: sprite.width, height: sprite.height, bitsPerComponent: 8, bitsPerPixel: 32,
                            bytesPerRow: sprite.width * 4, space: colorSpace, bitmapInfo: bitmap,
                            provider: provider, decode: nil, shouldInterpolate: false, intent: .defaultIntent)!
        guard let png = NSBitmapImageRep(cgImage: image).representation(using: .png, properties: [:]) else {
            throw ExportError.invalid("Can't encode \(name)")
        }
        try png.write(to: directory.appendingPathComponent(name + ".png"), options: .atomic)
    }
}
print("Unique RGB565A pixels: \(pixelBytes) B. Conservative total with tables: \(spriteIndexEstimate) B.")

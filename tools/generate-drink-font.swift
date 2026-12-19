// Generate small LVGL 8.3 bitmap fonts from an OFL-licensed Noto Sans SC font.
// Usage: swift tools/generate-drink-font.swift NotoSansSC.ttf main/ui/drink_ui.c main/ui/drink_font.c
import CoreGraphics
import CoreText
import Foundation

guard CommandLine.arguments.count == 4 else {
    fatalError("Expected input font, UI source, and output C file")
}

let fontURL = URL(fileURLWithPath: CommandLine.arguments[1])
let sourceURL = URL(fileURLWithPath: CommandLine.arguments[2])
let outputURL = URL(fileURLWithPath: CommandLine.arguments[3])
guard let provider = CGDataProvider(url: fontURL as CFURL), let graphicsFont = CGFont(provider) else {
    fatalError("Could not load Noto Sans SC")
}
let source = try String(contentsOf: sourceURL, encoding: .utf8)
let uiCharacters = Set(source.unicodeScalars.map(\.value).filter { $0 > 127 })
    .union(UInt32(32)...UInt32(126))

struct BitmapGlyph {
    let bytes: [UInt8]
    let width: Int
    let height: Int
    let x: Int
    let y: Int
    let advance: Int
}

func rasterize(_ codepoint: UInt32, using font: CTFont) -> BitmapGlyph {
    guard codepoint <= UInt16.max else { fatalError("Unsupported codepoint \(codepoint)") }
    var character = UniChar(codepoint)
    var glyph = CGGlyph()
    guard CTFontGetGlyphsForCharacters(font, &character, &glyph, 1), glyph != 0 else {
        fatalError("Missing U+\(String(codepoint, radix: 16))")
    }
    var advance = CGSize.zero
    CTFontGetAdvancesForGlyphs(font, .horizontal, &glyph, &advance, 1)
    let fixedAdvance = Int((advance.width * 16).rounded())
    guard let outline = CTFontCreatePathForGlyph(font, glyph, nil), !outline.isEmpty else {
        guard codepoint == 32 else { fatalError("Empty glyph for U+\(String(codepoint, radix: 16))") }
        return BitmapGlyph(bytes: [], width: 0, height: 0, x: 0, y: 0, advance: fixedAdvance)
    }

    let box = outline.boundingBoxOfPath.integral
    let width = Int(box.width)
    let height = Int(box.height)
    guard let context = CGContext(data: nil, width: width, height: height, bitsPerComponent: 8,
                                  bytesPerRow: 0, space: CGColorSpaceCreateDeviceGray(),
                                  bitmapInfo: CGImageAlphaInfo.none.rawValue),
          let pixels = context.data?.assumingMemoryBound(to: UInt8.self) else {
        fatalError("Could not allocate glyph bitmap")
    }

    context.setFillColor(gray: 0, alpha: 1)
    context.fill(CGRect(x: 0, y: 0, width: width, height: height))
    context.setShouldAntialias(true)
    context.translateBy(x: -box.minX, y: -box.minY)
    context.setFillColor(gray: 1, alpha: 1)
    context.addPath(outline)
    context.fillPath()

    var bytes = [UInt8](repeating: 0, count: (width * height + 1) / 2)
    for row in 0..<height {
        for column in 0..<width {
            let coverage = (UInt16(pixels[row * context.bytesPerRow + column]) * 15 + 127) / 255
            let index = row * width + column
            bytes[index / 2] |= UInt8(coverage) << (index.isMultiple(of: 2) ? 4 : 0)
        }
    }
    return BitmapGlyph(bytes: bytes, width: width, height: height,
                       x: Int(box.minX), y: Int(box.minY), advance: fixedAdvance)
}

func writeFont(name: String, size: CGFloat, characters: [UInt32], to output: inout String) {
    let font = CTFontCreateWithGraphicsFont(graphicsFont, size, nil, nil)
    var bitmapOffset = 0
    var descriptors = "    {0},\n"
    output += "\nstatic const uint8_t \(name)_bitmap[] = {\n"
    for codepoint in characters {
        let glyph = rasterize(codepoint, using: font)
        output += "    /* U+\(String(codepoint, radix: 16, uppercase: true)) */\n"
        for offset in stride(from: 0, to: glyph.bytes.count, by: 16) {
            let line = glyph.bytes[offset..<min(offset + 16, glyph.bytes.count)]
            output += "    " + line.map { String(format: "0x%02x", $0) }.joined(separator: ", ") + ",\n"
        }
        descriptors += "    {\(bitmapOffset), \(glyph.advance), \(glyph.width), \(glyph.height), \(glyph.x), \(glyph.y)},\n"
        bitmapOffset += glyph.bytes.count
    }
    let lowest = characters.first!
    let highest = characters.last!
    output += """
        };

        static const lv_font_fmt_txt_glyph_dsc_t \(name)_glyphs[] = {
        \(descriptors)};

        static const uint16_t \(name)_offsets[] = {

        """
    for offset in stride(from: 0, to: characters.count, by: 12) {
        let line = characters[offset..<min(offset + 12, characters.count)]
        output += "    " + line.map { String($0 - lowest) }.joined(separator: ", ") + ",\n"
    }
    let ascent = Int(ceil(CTFontGetAscent(font)))
    let descent = Int(ceil(CTFontGetDescent(font)))
    output += """
        };

        static const lv_font_fmt_txt_cmap_t \(name)_map[] = {
            {
                .range_start = \(lowest),
                .range_length = \(highest - lowest + 1),
                .glyph_id_start = 1,
                .unicode_list = \(name)_offsets,
                .list_length = \(characters.count),
                .type = LV_FONT_FMT_TXT_CMAP_SPARSE_TINY,
            },
        };

        static const lv_font_fmt_txt_dsc_t \(name)_data = {
            .glyph_bitmap = \(name)_bitmap,
            .glyph_dsc = \(name)_glyphs,
            .cmaps = \(name)_map,
            .cmap_num = 1,
            .bpp = 4,
        };

        const lv_font_t \(name) = {
            .get_glyph_dsc = lv_font_get_glyph_dsc_fmt_txt,
            .get_glyph_bitmap = lv_font_get_bitmap_fmt_txt,
            .line_height = \(ascent + descent),
            .base_line = \(descent),
            .dsc = &\(name)_data,
        };

        """
    print("\(name): \(characters.count) glyphs, \(bitmapOffset) bitmap bytes")
}

var output = """
    /** @file
     * @brief Noto Sans SC raster subsets for the LVGL drink interface.
     * Generated by tools/generate-drink-font.swift. See OFL-NotoSansSC.txt.
     */
    #include "lvgl.h"

    """
writeFont(name: "drink_font_zh", size: 17, characters: uiCharacters.sorted(), to: &output)
let clock = "0123456789:-".unicodeScalars.map(\.value).sorted()
writeFont(name: "drink_font_clock", size: 34, characters: clock, to: &output)
try output.write(to: outputURL, atomically: true, encoding: .utf8)

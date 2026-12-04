// FreeType 2 example: rasterizes text from a TrueType/OpenType font into a
// grayscale bitmap and prints it as terminal ASCII art.
//
// Usage: `./freetype_ascii [text] [path/to/font.ttf]`

#import "Basic";
#import "File";
#import "FreeType";

DEFAULT_FONTS :: string.[
    "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/TTF/DejaVuSans.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
    "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
    "/usr/share/fonts/noto/NotoSans-Bold.ttf",
    "/usr/share/fonts/noto/NotoSans-Regular.ttf",
    "/usr/share/fonts/liberation/LiberationSans-Bold.ttf",
    "/usr/share/fonts/liberation/LiberationSans-Regular.ttf",
    "/usr/share/fonts/Adwaita/AdwaitaSans-Regular.ttf",
    "/usr/share/fonts/gnu-free/FreeSansBold.ttf",
    "/usr/share/fonts/gnu-free/FreeSans.ttf",
];

find_font :: (args: [] string) -> string {
    if args.count >= 3  return args[2];
    for DEFAULT_FONTS {
        if file_exists(it)  return it;
    }
    return "";
}

main :: () {
    args := get_command_line_arguments();
    text := ifx args.count >= 2 then args[1] else "OJAY";
    font_path := find_font(args);
    if font_path.count == 0 {
        print("no system TTF font found; pass one as: freetype_ascii \"OJAY\" /path/to/font.ttf\n");
        exit(1);
    }

    lib: FT_Library;
    if FT_Init_FreeType(*lib) != 0 {
        print("FT_Init_FreeType failed\n");
        exit(1);
    }
    defer FT_Done_FreeType(lib);

    major, minor, patch: FT_Int;
    FT_Library_Version(lib, *major, *minor, *patch);

    c_path := to_c_string(font_path);
    defer free(c_path);
    face: FT_Face;
    if FT_New_Face(lib, c_path, 0, *face) != 0 {
        print("FT_New_Face failed for '%'\n", font_path);
        exit(1);
    }
    defer FT_Done_Face(face);

    FT_Set_Pixel_Sizes(face, 0, 18);
    print("FreeType %.%.% | % % | \"%\"\n",
          major, minor, patch,
          to_string(face.family_name),
          to_string(face.style_name),
          text);

    // First pass: measure bounding box
    pen_x: s64 = 0;
    min_x: s64 = 0;
    max_x: s64 = 0;
    max_top: s64 = 0;
    max_bot: s64 = 0;

    for i: 0..text.count - 1 {
        if FT_Load_Char(face, cast(FT_ULong) text[i], FT_LOAD_RENDER) != 0  continue;
        slot := face.glyph;
        gx0 := pen_x + cast(s64) slot.bitmap_left;
        gx1 := gx0 + cast(s64) slot.bitmap.width;
        top := cast(s64) slot.bitmap_top;
        bot := cast(s64) slot.bitmap.rows - top;
        if gx0 < min_x  min_x = gx0;
        if gx1 > max_x  max_x = gx1;
        if top > max_top  max_top = top;
        if bot > max_bot  max_bot = bot;
        pen_x += cast(s64) (slot.advance.x >> 6);
    }

    canvas_w := max_x - min_x;
    canvas_h := max_top + max_bot;
    if canvas_w <= 0 || canvas_h <= 0  return;

    canvas := NewArray(canvas_w * canvas_h, u8);
    defer free(canvas.data);

    // Second pass: composite glyphs into canvas
    pen_x = -min_x;
    for i: 0..text.count - 1 {
        if FT_Load_Char(face, cast(FT_ULong) text[i], FT_LOAD_RENDER) != 0  continue;
        slot := face.glyph;
        bm := slot.bitmap;
        pitch := cast(s64) bm.pitch;
        if pitch < 0  pitch = -pitch;

        for row: 0..cast(s64) bm.rows - 1 {
            cy := max_top - cast(s64) slot.bitmap_top + row;
            if cy < 0 || cy >= canvas_h  continue;
            for col: 0..cast(s64) bm.width - 1 {
                cx := pen_x + cast(s64) slot.bitmap_left + col;
                if cx < 0 || cx >= canvas_w  continue;
                v := bm.buffer[row * pitch + col];
                idx := cy * canvas_w + cx;
                if v > canvas[idx]  canvas[idx] = v;
            }
        }
        pen_x += cast(s64) (slot.advance.x >> 6);
    }

    ramp := " .:-=+*#%@";
    line := NewArray(canvas_w + 1, u8);
    defer free(line.data);

    for y: 0..canvas_h - 1 {
        for x: 0..canvas_w - 1 {
            v := cast(s64) canvas[y * canvas_w + x];
            ri := (v * (ramp.count - 1)) / 255;
            line[x] = ramp[ri];
        }
        line[canvas_w] = 0;
        print("%\n", to_string(line.data));
    }
}

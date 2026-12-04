// SDL3 bindings for Linux (x86-64 and AArch64): windowing, events, keyboard,
// mouse, gamepad, 2D renderer, audio, GL context, Vulkan surface, and SDL3 GPU.
//
// Linking: `ld.lld` honors the object's `.deplibs` (`libSDL3`); with GNU ld,
// pass `-lSDL3`.

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the SDL3 module is for Linux on x86-64 and AArch64";

#load "bindings.jai";

#scope_file
#import "Basic";
#scope_export

// Version encoding helpers (from SDL_version.h macros).
SDL_VERSIONNUM :: inline (major: s32, minor: s32, micro: s32) -> s32 {
    return major * 1_000_000 + minor * 1_000 + micro;
}
SDL_VERSIONNUM_MAJOR :: inline (version: s32) -> s32 { return version / 1_000_000; }
SDL_VERSIONNUM_MINOR :: inline (version: s32) -> s32 { return (version / 1_000) % 1_000; }
SDL_VERSIONNUM_MICRO :: inline (version: s32) -> s32 { return version % 1_000; }

// Keycode / button helpers (from SDL_keycode.h / SDL_mouse.h macros).
SDL_SCANCODE_TO_KEYCODE :: inline (scancode: SDL_Scancode) -> SDL_Keycode {
    return cast(SDL_Keycode) (cast(u32) scancode | SDLK_SCANCODE_MASK);
}
SDL_BUTTON_MASK :: inline (button: u32) -> SDL_MouseButtonFlags {
    return cast(SDL_MouseButtonFlags) (cast(u32) 1 << (button - 1));
}

// Rect helpers (from SDL_rect.h inline functions).
SDL_RectEmpty :: inline (r: *SDL_Rect) -> bool {
    return !r || r.w <= 0 || r.h <= 0;
}
SDL_RectEmptyFloat :: inline (r: *SDL_FRect) -> bool {
    return !r || r.w <= 0.0 || r.h <= 0.0;
}
SDL_PointInRect :: inline (p: *SDL_Point, r: *SDL_Rect) -> bool {
    return p != null && r != null && p.x >= r.x && p.x < (r.x + r.w) && p.y >= r.y && p.y < (r.y + r.h);
}
SDL_PointInRectFloat :: inline (p: *SDL_FPoint, r: *SDL_FRect) -> bool {
    return p != null && r != null && p.x >= r.x && p.x <= (r.x + r.w) && p.y >= r.y && p.y <= (r.y + r.h);
}

// Returns SDL_GetError() as a Jai string (points to SDL's thread-local buffer; do not free).
SDL_GetErrorString :: () -> string {
    s := SDL_GetError();
    if !s  return "";
    return to_string(s);
}

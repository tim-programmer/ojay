#!/usr/bin/env python3
"""Regenerates the generated Jai bindings in modules/ from installed system C
headers using tools/c2jai.py.

    tools/gen_modules.py [module ...]

With no arguments, regenerates every module whose C headers are installed.
"""
import os
import shutil
import subprocess
import sys

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
C2JAI = os.path.join(REPO, "tools", "c2jai.py")
MODS = os.path.join(REPO, "modules")


def pkg_cflags(pkg):
    try:
        return subprocess.check_output(
            ["pkg-config", "--cflags", pkg], text=True, stderr=subprocess.DEVNULL
        ).split()
    except (OSError, subprocess.CalledProcessError):
        return []


def run_c2jai(out_rel, args, cflags=()):
    out_path = os.path.join(MODS, out_rel)
    cmd = [sys.executable, C2JAI, *args, "-q", "-o", out_path]
    if cflags:
        cmd += ["--", *cflags]
    subprocess.check_call(cmd)
    lines = sum(1 for _ in open(out_path))
    print(f"generated {out_rel} ({lines} lines)")


def gen_sdl3():
    if not os.path.isfile("/usr/include/SDL3/SDL.h"):
        return False
    run_c2jai(
        "SDL3/bindings.jai",
        [
            "SDL3/SDL.h",
            "SDL3/SDL_vulkan.h",
            "--lib", "libSDL3",
            "--include", "/SDL3/",
            "--exclude", "SDL_test|SDL_opengl|SDL_opengles|SDL_oldnames|SDL_intrin|SDL_main",
            "--opaque-as-void", "^Vk",
        ],
        cflags=["-D_GNU_SOURCE", *pkg_cflags("sdl3")],
    )
    return True


def gen_gl():
    if not os.path.isfile("/usr/include/GL/glcorearb.h"):
        return False
    run_c2jai(
        "GL/bindings.jai",
        [
            "GL/glcorearb.h",
            "--proc-struct", "GL_Procedures",
            "--proc-using", "gl",
            "--include", r"/GL/glcorearb\.h$",
        ],
        cflags=["-DGL_GLEXT_PROTOTYPES"],
    )
    return True


def gen_gles3():
    if not os.path.isfile("/usr/include/GLES3/gl32.h"):
        return False
    run_c2jai(
        "GLES3/bindings.jai",
        [
            "GLES3/gl32.h",
            "--proc-struct", "GLES3_Procedures",
            "--proc-using", "gles3",
            "--include", "/GLES3/",
        ],
        cflags=["-DGL_GLEXT_PROTOTYPES"],
    )
    return True


def gen_egl():
    if not os.path.isfile("/usr/include/EGL/egl.h"):
        return False
    run_c2jai(
        "EGL/bindings.jai",
        [
            "EGL/egl.h",
            "--lib", "libEGL",
            "--include", r"/EGL/egl\.h$|/EGL/eglplatform\.h$",
            "--opaque-as-void", "^(wl_|_XDisplay|Display|xcb_)",
        ],
    )
    return True


def gen_vulkan():
    if not os.path.isfile("/usr/include/vulkan/vulkan.h"):
        return False
    common = [
        "vulkan/vulkan.h",
        "--include", r"/vulkan/vulkan_(core|wayland|xlib|xcb)\.h$",
        "--opaque-as-void", "^(wl_|_XDisplay|Display|xcb_)",
    ]
    cflags = [
        "-DVK_USE_PLATFORM_WAYLAND_KHR",
        "-DVK_USE_PLATFORM_XLIB_KHR",
        "-DVK_USE_PLATFORM_XCB_KHR",
    ]
    run_c2jai("Vulkan/types.jai", [*common, "--only-types"], cflags=cflags)
    run_c2jai(
        "Vulkan/functions.jai",
        [*common, "--only-functions", "--lib", "libvulkan"],
        cflags=cflags,
    )
    run_c2jai(
        "Vulkan/procs.jai",
        [
            *common,
            "--only-functions",
            "--proc-struct", "Vk_Procedures",
            "--proc-using", "vk_procs",
        ],
        cflags=cflags,
    )
    return True


def gen_wayland():
    if not os.path.isfile("/usr/include/wayland-client.h"):
        return False
    run_c2jai(
        "Wayland/bindings.jai",
        [
            "wayland-client.h",
            "--lib", "libwayland-client",
            "--include", "/wayland-",
        ],
    )
    return True


def gen_x11():
    if not os.path.isfile("/usr/include/X11/Xlib.h"):
        return False
    run_c2jai(
        "X11/bindings.jai",
        [
            "X11/Xlib.h",
            "X11/Xutil.h",
            "X11/keysym.h",
            "--lib", "libX11",
            "--include", r"/X11/(X|Xlib|Xutil|keysym|keysymdef)\.h$",
        ],
    )
    return True


def gen_freetype():
    cflags = pkg_cflags("freetype2")
    if not cflags and not os.path.isdir("/usr/include/freetype2"):
        return False
    if not cflags:
        cflags = ["-I/usr/include/freetype2"]
    run_c2jai(
        "FreeType/bindings.jai",
        [
            "ft2build.h",
            "--extra-header", "#include <ft2build.h>\n#include FT_FREETYPE_H",
            "--lib", "libfreetype",
            "--include", "/freetype2/",
        ],
        cflags=cflags,
    )
    return True


GENERATORS = {
    "SDL3": gen_sdl3,
    "GL": gen_gl,
    "GLES3": gen_gles3,
    "EGL": gen_egl,
    "Vulkan": gen_vulkan,
    "Wayland": gen_wayland,
    "X11": gen_x11,
    "FreeType": gen_freetype,
}


def main():
    wanted = sys.argv[1:] or list(GENERATORS.keys())
    for name in wanted:
        if name not in GENERATORS:
            sys.stderr.write(f"unknown module '{name}' (choices: {', '.join(GENERATORS)})\n")
            return 2
        if not GENERATORS[name]():
            print(f"skipped {name} (headers not installed)")
    return 0


if __name__ == "__main__":
    sys.exit(main())

# Linux Graphics, Multimedia & Binding Generation

ojay ships on-disk modules for Linux desktop graphics, windowing, font
rendering, and dynamic library loading in `modules/`. CMake stages them into
`build/lib/ojay/modules/` and installs them to `<prefix>/lib/ojay/modules/`. All
`ojay-*` compilers and `ojay-lsp` discover them automatically (also via
`$OJAY_MODULES_DIR`), without needing `-I`.

Every shipped Linux module begins with:

```jai
#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "...";
```

so bare-metal `ojay-arm32` and `ojay-riscv` builds stay lean and reject them
with a clear compile-time error.

## Shipped Modules

### `Dynamic_Library`

Ergonomic wrapper over POSIX `dlopen` / `dlsym` / `dlclose` / `dlerror`:

* `Library_Handle`, `open_library`, `try_open_library`, `close_library`,
  `get_symbol`, `get_proc`, `last_library_error`.

```jai
#import "Dynamic_Library";
lib, ok := try_open_library(.["libvulkan.so.1", "libvulkan.so"]);
defer close_library(lib);
```

### `SDL3`

SDL 3 bindings (`SDL3/SDL.h` + `SDL3/SDL_vulkan.h`): windowing, events,
keyboard/mouse/gamepad input, audio, 2D renderer, OpenGL/Vulkan/GPU hooks, plus
version (`SDL_VERSIONNUM*`), keycode (`SDL_SCANCODE_TO_KEYCODE`,
`SDL_BUTTON_MASK`), rect (`SDL_RectEmpty*`, `SDL_PointInRect*`), and
`SDL_GetErrorString()` helpers.

* Linking: `#system_library "libSDL3"` (`ld.lld` honors `.deplibs`; with GNU
  `ld`, pass `-lSDL3`).

### `GL`

OpenGL 4.6 Core Profile constants, types, and `gl: GL_Procedures` (exported via
`using gl;`), populated at runtime once a GL context is current:

```jai
#import "SDL3";
#import "GL";

gl_load(SDL_GL_GetProcAddress);    // or gl_load(eglGetProcAddress), or gl_load_from_library()
glClearColor(0.1, 0.2, 0.3, 1.0);
glClear(GL_COLOR_BUFFER_BIT);
```

No link-time dependency on `libGL`.

### `GLES3`

OpenGL ES 3.2 constants, types, and `gles3: GLES3_Procedures` (exported via
`using gles3;`), populated via `gles3_load(eglGetProcAddress)`,
`gles3_load(SDL_GL_GetProcAddress)`, or `gles3_load_from_library()`.

### `EGL`

EGL 1.5 bindings plus common platform extension constants
(`EGL_PLATFORM_WAYLAND_KHR`, `EGL_PLATFORM_X11_KHR`, `EGL_PLATFORM_GBM_KHR`,
`EGL_PLATFORM_SURFACELESS_MESA`, `EGL_PLATFORM_DEVICE_EXT`).

* Linking: `#system_library "libEGL"` (`-lEGL` with GNU `ld`).

### `Vulkan`

Vulkan 1.4 Core + Linux WSI (`Wayland`, `Xlib`, `XCB`) bindings and version
helpers (`VK_MAKE_API_VERSION`, `VK_API_VERSION_*`), with a module parameter
`#module_parameters (LINK_VULKAN := true)`:

* **Static/linked loader** (`#import "Vulkan";`, default `LINK_VULKAN = true`):
  Declares core and WSI commands as `#foreign libvulkan` (`-lvulkan` with GNU
  `ld`). Extension functions can still be loaded via `vk_get_instance_proc` /
  `vk_get_device_proc`.
* **Dynamic loader** (`#import "Vulkan"(LINK_VULKAN = false);`):
  Zero link-time dependency on `libvulkan`. All commands live in
  `vk_procs: Vk_Procedures` (exported via `using vk_procs;`) and are loaded at
  runtime via `vk_load_library()` or
  `vk_load_global(SDL_Vulkan_GetVkGetInstanceProcAddr())`, followed by
  `vk_load_instance(instance)` and `vk_load_device(device)`.

### `Wayland`

`libwayland-client` core bindings, protocol interfaces, listener structs, and
inline protocol helpers (`wl_display_sync`, `wl_display_get_registry`,
`wl_registry_bind`, `wl_compositor_create_surface`, etc.).

* Linking: `#system_library "libwayland-client"` (`-lwayland-client` with GNU
  `ld`).

### `X11`

Xlib, Xutil, and keysym bindings plus standard macro helpers (`DefaultScreen`,
`DefaultRootWindow`, `RootWindow`, `BlackPixel`, `WhitePixel`, `DefaultVisual`,
`DefaultDepth`, `DefaultColormap`, `DefaultGC`).

* Linking: `#system_library "libX11"` (`-lX11` with GNU `ld`).

### `FreeType`

FreeType 2 font-rasterization bindings (`#system_library "libfreetype"`,
`-lfreetype` with GNU `ld`).

See [Examples](examples.md) for runnable `sdl3_2d`, `sdl3_gl`, `sdl3_vulkan`,
and `freetype_ascii` programs.

## Generating C Bindings (`tools/c2jai.py`)

`tools/c2jai.py` is a `libclang`-based C header to Jai binding generator:

```sh
tools/c2jai.py /usr/include/SDL3/SDL.h --lib libSDL3 \
    --include '/SDL3/' -o modules/SDL3/bindings.jai -- -D_GNU_SOURCE

tools/c2jai.py /usr/include/GL/glcorearb.h --proc-struct GL_Procedures \
    --proc-using gl --include '/GL/glcorearb\.h$' -o modules/GL/bindings.jai \
    -- -DGL_GLEXT_PROTOTYPES
```

Capabilities:
* Parses headers and computes target layouts via `libclang` (`clang.cindex`).
* Translates typedefs, structs, unions, anonymous nested structs/unions, opaque
  forward declarations, bitfield structs (packed to exact clang size and
  alignment), flexible array members, enums (with exact C underlying types),
  `#foreign` functions (including C varargs), `#elsewhere` extern globals,
  dynamic procedure loader tables (`--proc-struct` / `--proc-using`), and
  `#define` constants (integers, hex, floats, strings, pointer casts, and
  computed macro expressions expanded via `clang -E`).
* Emits `#assert size_of(T) == N;` for every complete struct and union so layout
  agreement with C is checked at compile time.

### Regenerating and Verifying Shipped Modules

* `tools/gen_modules.py [module ...]` regenerates the shipped bindings in
  `modules/` from installed system C headers (with no arguments, regenerates
  every module whose headers are installed).
* `tools/check_c_abi.py` verifies the generated bindings against installed C
  headers using `clang` (function signatures, struct sizes/offsets, and constant
  values).

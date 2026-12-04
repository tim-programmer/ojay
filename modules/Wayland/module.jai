// Wayland client bindings for Linux (x86-64 and AArch64): libwayland-client
// core API, protocol interfaces, listener structs, and inline protocol helpers.
//
// Linking: `ld.lld` honors `.deplibs` (`libwayland-client`); with GNU ld, pass
// `-lwayland-client`.

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the Wayland module is for Linux on x86-64 and AArch64";

#load "bindings.jai";

// Core Wayland client protocol helpers (defined as `static inline` in wayland-client-protocol.h).

wl_display_sync :: inline (display: *wl_display) -> *wl_callback {
    return cast(*wl_callback) wl_proxy_marshal_flags(
        cast(*wl_proxy) display, WL_DISPLAY_SYNC, *wl_callback_interface,
        wl_proxy_get_version(cast(*wl_proxy) display), 0, null);
}

wl_display_get_registry :: inline (display: *wl_display) -> *wl_registry {
    return cast(*wl_registry) wl_proxy_marshal_flags(
        cast(*wl_proxy) display, WL_DISPLAY_GET_REGISTRY, *wl_registry_interface,
        wl_proxy_get_version(cast(*wl_proxy) display), 0, null);
}

wl_registry_add_listener :: inline (registry: *wl_registry, listener: *wl_registry_listener, data: *void) -> s32 {
    return wl_proxy_add_listener(cast(*wl_proxy) registry, cast(*() #c_call) listener, data);
}

wl_registry_bind :: inline (registry: *wl_registry, name: u32, iface: *wl_interface, version: u32) -> *void {
    return cast(*void) wl_proxy_marshal_flags(
        cast(*wl_proxy) registry, WL_REGISTRY_BIND, iface, version, 0,
        name, iface.name, version, null);
}

wl_registry_destroy :: inline (registry: *wl_registry) {
    wl_proxy_destroy(cast(*wl_proxy) registry);
}

wl_callback_add_listener :: inline (cb: *wl_callback, listener: *wl_callback_listener, data: *void) -> s32 {
    return wl_proxy_add_listener(cast(*wl_proxy) cb, cast(*() #c_call) listener, data);
}

wl_callback_destroy :: inline (cb: *wl_callback) {
    wl_proxy_destroy(cast(*wl_proxy) cb);
}

wl_compositor_create_surface :: inline (compositor: *wl_compositor) -> *wl_surface {
    return cast(*wl_surface) wl_proxy_marshal_flags(
        cast(*wl_proxy) compositor, WL_COMPOSITOR_CREATE_SURFACE, *wl_surface_interface,
        wl_proxy_get_version(cast(*wl_proxy) compositor), 0, null);
}

wl_compositor_destroy :: inline (compositor: *wl_compositor) {
    wl_proxy_destroy(cast(*wl_proxy) compositor);
}

wl_surface_attach :: inline (surface: *wl_surface, buffer: *wl_buffer, x: s32, y: s32) {
    wl_proxy_marshal_flags(cast(*wl_proxy) surface, WL_SURFACE_ATTACH, null,
        wl_proxy_get_version(cast(*wl_proxy) surface), 0, buffer, x, y);
}

wl_surface_damage :: inline (surface: *wl_surface, x: s32, y: s32, width: s32, height: s32) {
    wl_proxy_marshal_flags(cast(*wl_proxy) surface, WL_SURFACE_DAMAGE, null,
        wl_proxy_get_version(cast(*wl_proxy) surface), 0, x, y, width, height);
}

wl_surface_damage_buffer :: inline (surface: *wl_surface, x: s32, y: s32, width: s32, height: s32) {
    wl_proxy_marshal_flags(cast(*wl_proxy) surface, WL_SURFACE_DAMAGE_BUFFER, null,
        wl_proxy_get_version(cast(*wl_proxy) surface), 0, x, y, width, height);
}

wl_surface_frame :: inline (surface: *wl_surface) -> *wl_callback {
    return cast(*wl_callback) wl_proxy_marshal_flags(
        cast(*wl_proxy) surface, WL_SURFACE_FRAME, *wl_callback_interface,
        wl_proxy_get_version(cast(*wl_proxy) surface), 0, null);
}

wl_surface_commit :: inline (surface: *wl_surface) {
    wl_proxy_marshal_flags(cast(*wl_proxy) surface, WL_SURFACE_COMMIT, null,
        wl_proxy_get_version(cast(*wl_proxy) surface), 0);
}

wl_surface_destroy :: inline (surface: *wl_surface) {
    wl_proxy_marshal_flags(cast(*wl_proxy) surface, WL_SURFACE_DESTROY, null,
        wl_proxy_get_version(cast(*wl_proxy) surface), WL_MARSHAL_FLAG_DESTROY);
}

wl_shm_create_pool :: inline (shm: *wl_shm, fd: s32, size: s32) -> *wl_shm_pool {
    return cast(*wl_shm_pool) wl_proxy_marshal_flags(
        cast(*wl_proxy) shm, WL_SHM_CREATE_POOL, *wl_shm_pool_interface,
        wl_proxy_get_version(cast(*wl_proxy) shm), 0, null, fd, size);
}

wl_shm_pool_create_buffer :: inline (pool: *wl_shm_pool, offset: s32, width: s32, height: s32, stride: s32, format: u32) -> *wl_buffer {
    return cast(*wl_buffer) wl_proxy_marshal_flags(
        cast(*wl_proxy) pool, WL_SHM_POOL_CREATE_BUFFER, *wl_buffer_interface,
        wl_proxy_get_version(cast(*wl_proxy) pool), 0, null, offset, width, height, stride, format);
}

wl_shm_pool_destroy :: inline (pool: *wl_shm_pool) {
    wl_proxy_marshal_flags(cast(*wl_proxy) pool, WL_SHM_POOL_DESTROY, null,
        wl_proxy_get_version(cast(*wl_proxy) pool), WL_MARSHAL_FLAG_DESTROY);
}

wl_buffer_destroy :: inline (buffer: *wl_buffer) {
    wl_proxy_marshal_flags(cast(*wl_proxy) buffer, WL_BUFFER_DESTROY, null,
        wl_proxy_get_version(cast(*wl_proxy) buffer), WL_MARSHAL_FLAG_DESTROY);
}

wl_seat_add_listener :: inline (seat: *wl_seat, listener: *wl_seat_listener, data: *void) -> s32 {
    return wl_proxy_add_listener(cast(*wl_proxy) seat, cast(*() #c_call) listener, data);
}

wl_seat_get_pointer :: inline (seat: *wl_seat) -> *wl_pointer {
    return cast(*wl_pointer) wl_proxy_marshal_flags(
        cast(*wl_proxy) seat, WL_SEAT_GET_POINTER, *wl_pointer_interface,
        wl_proxy_get_version(cast(*wl_proxy) seat), 0, null);
}

wl_seat_get_keyboard :: inline (seat: *wl_seat) -> *wl_keyboard {
    return cast(*wl_keyboard) wl_proxy_marshal_flags(
        cast(*wl_proxy) seat, WL_SEAT_GET_KEYBOARD, *wl_keyboard_interface,
        wl_proxy_get_version(cast(*wl_proxy) seat), 0, null);
}

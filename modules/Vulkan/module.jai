// Vulkan 1.4 Core + Linux WSI (Wayland, Xlib, XCB) bindings and dynamic
// procedure loader for Linux (x86-64 and AArch64).
//
// Two linking modes via module parameter `LINK_VULKAN`:
//   * `#import "Vulkan";` (default, LINK_VULKAN = true):
//     Declares all core + WSI commands as `#foreign libvulkan`. `ld.lld` honors
//     `.deplibs`; with GNU ld, pass `-lvulkan`. Extension functions can still
//     be loaded dynamically with `vk_get_instance_proc` / `vk_get_device_proc`.
//   * `#import "Vulkan"(LINK_VULKAN = false);`:
//     No link-time dependency on libvulkan. All commands live in
//     `vk_procs: Vk_Procedures` (exported via `using vk_procs;`) and are loaded
//     at runtime via `vk_load_library()` (or `vk_load_global(SDL_Vulkan_GetVkGetInstanceProcAddr())`),
//     then `vk_load_instance(instance)` and `vk_load_device(device)`.

#module_parameters (LINK_VULKAN := true);

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the Vulkan module is for Linux on x86-64 and AArch64";

#load "types.jai";

#if LINK_VULKAN {
    #load "functions.jai";
} else {
    #load "procs.jai";
}

#scope_file
#import "Basic";
DL :: #import "Dynamic_Library";
#scope_export

// Version encoding / decoding helpers (from vulkan_core.h macros).
VK_MAKE_API_VERSION :: inline (variant: u32, major: u32, minor: u32, patch: u32) -> u32 {
    return (variant << 29) | (major << 22) | (minor << 12) | patch;
}
VK_API_VERSION_VARIANT :: inline (version: u32) -> u32 { return version >> 29; }
VK_API_VERSION_MAJOR   :: inline (version: u32) -> u32 { return (version >> 22) & 0x7F; }
VK_API_VERSION_MINOR   :: inline (version: u32) -> u32 { return (version >> 12) & 0x3FF; }
VK_API_VERSION_PATCH   :: inline (version: u32) -> u32 { return version & 0xFFF; }
VK_MAKE_VERSION :: inline (major: u32, minor: u32, patch: u32) -> u32 {
    return (major << 22) | (minor << 12) | patch;
}

// Loads a single instance or device extension procedure by name.
vk_get_instance_proc :: (instance: VkInstance, name: string, $T: Type) -> T {
    buf: [256] u8 = ---;
    if name.count >= buf.count  return null;
    memcpy(buf.data, name.data, name.count);
    buf[name.count] = 0;
    return cast(T) vkGetInstanceProcAddr(instance, buf.data);
}

vk_get_device_proc :: (device: VkDevice, name: string, $T: Type) -> T {
    buf: [256] u8 = ---;
    if name.count >= buf.count  return null;
    memcpy(buf.data, name.data, name.count);
    buf[name.count] = 0;
    return cast(T) vkGetDeviceProcAddr(device, buf.data);
}

#if !LINK_VULKAN {
    // Opens libvulkan.so.1 dynamically and loads global Vulkan entry points
    // (vkGetInstanceProcAddr, vkEnumerateInstanceVersion, vkCreateInstance, ...).
    vk_load_library :: (procs: *Vk_Procedures = *vk_procs) -> bool {
        lib, ok := DL.try_open_library(.["libvulkan.so.1", "libvulkan.so"]);
        if !ok  return false;
        gipa := DL.get_proc(lib, "vkGetInstanceProcAddr", PFN_vkGetInstanceProcAddr);
        if !gipa  return false;
        return vk_load_global(procs, gipa) > 0;
    }

    // Loads global entry points given vkGetInstanceProcAddr (e.g. from SDL_Vulkan_GetVkGetInstanceProcAddr).
    vk_load_global :: (procs: *Vk_Procedures, get_instance_proc: PFN_vkGetInstanceProcAddr) -> s64 {
        if !get_instance_proc  return 0;
        procs.vkGetInstanceProcAddr = get_instance_proc;
        info := type_info(Vk_Procedures);
        base := cast(*u8) procs;
        buf: [256] u8 = ---;
        loaded: s64 = 1;
        for info.members {
            if it.type.type != .PROCEDURE  continue;
            if it.name == "vkGetInstanceProcAddr"  continue;
            if it.name.count >= buf.count  continue;
            memcpy(buf.data, it.name.data, it.name.count);
            buf[it.name.count] = 0;
            fn := get_instance_proc(null, buf.data);
            if fn {
                slot := cast(**void) (base + it.offset_in_bytes);
                slot.* = cast(*void) fn;
                loaded += 1;
            }
        }
        return loaded;
    }

    vk_load_global :: (get_instance_proc: PFN_vkGetInstanceProcAddr) -> s64 {
        return vk_load_global(*vk_procs, get_instance_proc);
    }

    // Overload accepting SDL3's SDL_FunctionPointer (`() #c_call`).
    vk_load_global :: (get_instance_proc: () #c_call) -> s64 {
        return vk_load_global(*vk_procs, cast(PFN_vkGetInstanceProcAddr) get_instance_proc);
    }

    // Loads all instance-level (and loader-dispatched device) commands for `instance`.
    vk_load_instance :: (procs: *Vk_Procedures, instance: VkInstance) -> s64 {
        if !procs.vkGetInstanceProcAddr || !instance  return 0;
        info := type_info(Vk_Procedures);
        base := cast(*u8) procs;
        buf: [256] u8 = ---;
        loaded: s64 = 0;
        for info.members {
            if it.type.type != .PROCEDURE  continue;
            if it.name == "vkGetInstanceProcAddr"  continue;
            if it.name.count >= buf.count  continue;
            memcpy(buf.data, it.name.data, it.name.count);
            buf[it.name.count] = 0;
            fn := procs.vkGetInstanceProcAddr(instance, buf.data);
            if fn {
                slot := cast(**void) (base + it.offset_in_bytes);
                slot.* = cast(*void) fn;
                loaded += 1;
            }
        }
        return loaded;
    }

    vk_load_instance :: (instance: VkInstance) -> s64 {
        return vk_load_instance(*vk_procs, instance);
    }

    // Upgrades device-level commands in `procs` to direct ICD pointers for `device`.
    vk_load_device :: (procs: *Vk_Procedures, device: VkDevice) -> s64 {
        if !procs.vkGetDeviceProcAddr || !device  return 0;
        info := type_info(Vk_Procedures);
        base := cast(*u8) procs;
        buf: [256] u8 = ---;
        loaded: s64 = 0;
        for info.members {
            if it.type.type != .PROCEDURE  continue;
            if it.name == "vkGetInstanceProcAddr" || it.name == "vkGetDeviceProcAddr"  continue;
            if it.name.count >= buf.count  continue;
            memcpy(buf.data, it.name.data, it.name.count);
            buf[it.name.count] = 0;
            fn := procs.vkGetDeviceProcAddr(device, buf.data);
            if fn {
                slot := cast(**void) (base + it.offset_in_bytes);
                slot.* = cast(*void) fn;
                loaded += 1;
            }
        }
        return loaded;
    }

    vk_load_device :: (device: VkDevice) -> s64 {
        return vk_load_device(*vk_procs, device);
    }
}

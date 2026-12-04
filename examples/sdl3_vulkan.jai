// SDL3 + Vulkan example: dynamically loads libvulkan via Vulkan's zero-link
// mode (`LINK_VULKAN = false`), creates a VkInstance and (when not `--headless`)
// an SDL3 Vulkan window surface via `SDL_Vulkan_CreateSurface`, and inspects
// available Vulkan physical devices, queue families, and surface formats.
//
// Headless smoke run: `./sdl3_vulkan --headless`

#import "Basic";
#import "SDL3";
#import "Vulkan"(LINK_VULKAN = false);

has_flag :: (flag: string) -> bool {
    for get_command_line_arguments() {
        if it == flag  return true;
    }
    return false;
}

device_type_name :: (t: VkPhysicalDeviceType) -> string {
    if t == {
        case .VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU; return "integrated GPU";
        case .VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;   return "discrete GPU";
        case .VK_PHYSICAL_DEVICE_TYPE_VIRTUAL_GPU;    return "virtual GPU";
        case .VK_PHYSICAL_DEVICE_TYPE_CPU;            return "CPU";
        case; return "other";
    }
}

main :: () {
    headless := has_flag("--headless");

    win: *SDL_Window;
    ext_count: u32 = 0;
    ext_names: **u8 = null;

    if !headless {
        if !SDL_Init(SDL_INIT_VIDEO) {
            print("SDL_Init failed: %\n", SDL_GetErrorString());
            exit(1);
        }
        win = SDL_CreateWindow("ojay SDL3 + Vulkan", 640, 480, SDL_WINDOW_VULKAN);
        if !win {
            print("SDL_CreateWindow(VULKAN) failed: %\n", SDL_GetErrorString());
            SDL_Quit();
            exit(1);
        }
        if vk_load_global(SDL_Vulkan_GetVkGetInstanceProcAddr()) == 0 {
            print("failed to load Vulkan entry points from SDL3\n");
            exit(1);
        }
        ext_names = SDL_Vulkan_GetInstanceExtensions(*ext_count);
    } else {
        if !vk_load_library() {
            print("failed to open libvulkan.so.1\n");
            exit(1);
        }
    }
    defer if win { SDL_DestroyWindow(win); SDL_Quit(); }

    api_ver: u32 = VK_MAKE_API_VERSION(0, 1, 0, 0);
    if vkEnumerateInstanceVersion  vkEnumerateInstanceVersion(*api_ver);
    print("Vulkan loader %.%.% (SDL extensions: %)\n",
          VK_API_VERSION_MAJOR(api_ver),
          VK_API_VERSION_MINOR(api_ver),
          VK_API_VERSION_PATCH(api_ver),
          ext_count);

    app_info: VkApplicationInfo;
    app_info.sType = .VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app_info.pApplicationName = "ojay_sdl3_vulkan";
    app_info.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.pEngineName = "ojay";
    app_info.engineVersion = VK_MAKE_VERSION(0, 1, 0);
    app_info.apiVersion = VK_MAKE_API_VERSION(0, 1, 1, 0);

    ci: VkInstanceCreateInfo;
    ci.sType = .VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ci.pApplicationInfo = *app_info;
    ci.enabledExtensionCount = ext_count;
    ci.ppEnabledExtensionNames = ext_names;

    inst: VkInstance;
    res := vkCreateInstance(*ci, null, *inst);
    if res != .VK_SUCCESS {
        print("vkCreateInstance failed: %\n", cast(s32) res);
        exit(1);
    }
    n_loaded := vk_load_instance(inst);
    defer vkDestroyInstance(inst, null);
    print("loaded % Vulkan instance procedures\n", n_loaded);

    surface: VkSurfaceKHR;
    if win {
        if !SDL_Vulkan_CreateSurface(win, inst, null, *surface) {
            print("SDL_Vulkan_CreateSurface failed: %\n", SDL_GetErrorString());
            exit(1);
        }
    }
    defer if surface  vkDestroySurfaceKHR(inst, surface, null);

    dev_count: u32 = 0;
    vkEnumeratePhysicalDevices(inst, *dev_count, null);
    print("physical devices: %\n", dev_count);
    if dev_count == 0  return;

    devs := NewArray(cast(s64) dev_count, VkPhysicalDevice);
    defer free(devs.data);
    vkEnumeratePhysicalDevices(inst, *dev_count, devs.data);

    for dev, idx: devs {
        props: VkPhysicalDeviceProperties;
        vkGetPhysicalDeviceProperties(dev, *props);

        qcount: u32 = 0;
        vkGetPhysicalDeviceQueueFamilyProperties(dev, *qcount, null);
        queues := NewArray(cast(s64) qcount, VkQueueFamilyProperties);
        defer free(queues.data);
        vkGetPhysicalDeviceQueueFamilyProperties(dev, *qcount, queues.data);

        gfx_family: s32 = -1;
        for q, qi: queues {
            if (q.queueFlags & cast(VkQueueFlags) VK_QUEUE_GRAPHICS_BIT) != 0 {
                gfx_family = cast(s32) qi;
                break;
            }
        }

        print("  [%] % (%, Vulkan %.%.%, queue families: %, graphics family: %)\n",
              idx,
              to_string(props.deviceName.data),
              device_type_name(props.deviceType),
              VK_API_VERSION_MAJOR(props.apiVersion),
              VK_API_VERSION_MINOR(props.apiVersion),
              VK_API_VERSION_PATCH(props.apiVersion),
              qcount,
              gfx_family);

        if surface && gfx_family >= 0 {
            present: VkBool32 = 0;
            vkGetPhysicalDeviceSurfaceSupportKHR(dev, cast(u32) gfx_family, surface, *present);
            fmt_count: u32 = 0;
            vkGetPhysicalDeviceSurfaceFormatsKHR(dev, surface, *fmt_count, null);
            print("      surface present=% formats=%\n", present != 0, fmt_count);
        }
    }
}

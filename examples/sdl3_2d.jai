// SDL3 2D renderer example: window, hardware-accelerated 2D primitives,
// keyboard/event handling, and an SDL log callback establishing a Jai context
// via `#Context`.
//
// Controls: Space pauses/resumes, Escape or Q quits.
// Headless smoke run: `SDL_VIDEODRIVER=dummy ./sdl3_2d --frames 3`

#import "Basic";
#import "Math";
#import "String";
#import "SDL3";

sdl_log_callback :: (userdata: *void, category: s32, priority: SDL_LogPriority, message: *u8) #c_call {
    ctx: #Context;
    push_context ctx {
        if message  log("[SDL cat=% pri=%] %", category, cast(s32) priority, to_string(message));
    }
}

parse_max_frames :: () -> s64 {
    args := get_command_line_arguments();
    i := 1;
    while i + 1 < args.count {
        if args[i] == "--frames" {
            n, ok := string_to_int(args[i + 1]);
            if ok && n > 0  return n;
        }
        i += 1;
    }
    return 0;
}

main :: () {
    max_frames := parse_max_frames();

    SDL_SetLogOutputFunction(sdl_log_callback, null);
    if !SDL_Init(SDL_INIT_VIDEO) {
        print("SDL_Init failed: %\n", SDL_GetErrorString());
        exit(1);
    }
    defer SDL_Quit();

    ver := SDL_GetVersion();
    print("SDL %.%.% (driver: %)\n",
          SDL_VERSIONNUM_MAJOR(ver), SDL_VERSIONNUM_MINOR(ver), SDL_VERSIONNUM_MICRO(ver),
          to_string(SDL_GetCurrentVideoDriver()));

    window: *SDL_Window;
    renderer: *SDL_Renderer;
    if !SDL_CreateWindowAndRenderer("ojay SDL3 2D", 800, 600, SDL_WINDOW_RESIZABLE, *window, *renderer) {
        print("SDL_CreateWindowAndRenderer failed: %\n", SDL_GetErrorString());
        exit(1);
    }
    defer SDL_DestroyWindow(window);
    defer SDL_DestroyRenderer(renderer);

    SDL_Log("window and 2D renderer ready");

    running := true;
    paused := false;
    angle: float32 = 0.0;
    frames: s64 = 0;

    while running {
        ev: SDL_Event;
        while SDL_PollEvent(*ev) {
            if ev.type == cast(u32) SDL_EVENT_QUIT {
                running = false;
            } else if ev.type == cast(u32) SDL_EVENT_KEY_DOWN {
                if ev.key.key == SDLK_ESCAPE || ev.key.key == SDLK_Q {
                    running = false;
                } else if ev.key.key == SDLK_SPACE {
                    paused = !paused;
                }
            }
        }

        w, h: s32 = 800, 600;
        SDL_GetWindowSize(window, *w, *h);

        SDL_SetRenderDrawColor(renderer, 18, 22, 34, 255);
        SDL_RenderClear(renderer);

        cx := cast(float32) w * 0.5;
        cy := cast(float32) h * 0.5;
        radius := min(cx, cy) * 0.45;

        // Draw 8 orbiting colored squares
        for i: 0..7 {
            a := angle + cast(float32) i * (TAU / 8.0);
            r: SDL_FRect;
            r.w = 48.0;
            r.h = 48.0;
            r.x = cx + cos(a) * radius - r.w * 0.5;
            r.y = cy + sin(a) * radius - r.h * 0.5;

            cr := cast(u8) (127.0 + 127.0 * sin(a));
            cg := cast(u8) (127.0 + 127.0 * sin(a + 2.094));
            cb := cast(u8) (127.0 + 127.0 * sin(a + 4.188));
            SDL_SetRenderDrawColor(renderer, cr, cg, cb, 255);
            SDL_RenderFillRect(renderer, *r);
        }

        SDL_RenderPresent(renderer);
        if !paused  angle += 0.03;
        frames += 1;
        if max_frames > 0 && frames >= max_frames  break;
        SDL_Delay(16);
    }

    print("rendered % frames\n", frames);
}

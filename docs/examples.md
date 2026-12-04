# Examples

`examples/` holds desktop, graphics, embedded, and RTOS programs, built with
CMake (compiling with the ojay compiler of each target, then linking with the
platform's linker, using the same commands as in [Linking](usage.md#linking)):

```sh
cmake -S examples -B examples/build -G Ninja   # -DOJAY=<ojay build or install prefix>
ninja -C examples/build                        # all examples, for each board they support
ninja -C examples/build run-timer_irq-mcxn947  # build, then run on the attached board
```

## Targets

Each example has targets per board:
* `<name>-linux`, `<name>-mcxn947`, and `<name>-esp32c6` build `<name>`,
  `<name>-mcxn947.elf`, and `<name>-esp32c6.elf`.
* `run-<name>-<board>` runs an example (on hardware through
  `tools/run_mcxn947.py --flash` or `tools/run_esp32c6.py`, which loads into
  SRAM).
* `flash-<name>-mcxn947` programs the board and resets it, so it runs without a
  debugger (console on the MCU-Link's virtual COM port).
* `flash-<name>-esp32c6` writes `<name>-esp32c6-app.bin` (made by
  `<name>-esp32c6-app`) to the ESP-IDF application partition at `0x10000`.
* `-DOJAY_MCXN947_IMAGE=ram` links the MCX N947 images for SRAM instead of
  flash; their `run-` targets then leave flash alone.
* Boards whose toolchain is missing (and Linux examples whose C libraries are
  missing) are skipped automatically.

## Available Examples

| Example | Targets | What it shows |
|---------|---------|---------------|
| `hello` | Linux, MCX N947, ESP32-C6 | a tour of the language |
| `blink` | MCX N947 | the red LED from registers written by hand, timed by polling SysTick |
| `timer_irq` | MCX N947 | a `#c_call` procedure as an interrupt handler: the vector table copied to a `#align 256` global and `VTOR` pointed at it, the MRT timer interrupting 1000 times a second, `#asm` (`cpsie`, `dsb`/`isb`, `wfi`), and the timer's count compared with the runtime's clock |
| `breathe` | MCX N947 | the RGB LED fading through the colours by software PWM from the timer interrupt (12800/s), with a gamma-corrected brightness curve computed by `#run` (`Math`'s `cos` and `pow` at compile time) into a constant table, checked by `#assert`, and previewed in the build log |
| `rgb_threads` | MCX N947 | the `Thread` module on bare metal: a thread per LED colour and a busy one counting primes, first cooperative, then with 1 ms time slices (the blinkers' worst lateness drops from about 35 ms to 0), with a `Mutex` and a `Semaphore` |
| `chip_info` | Linux, MCX N947, ESP32-C6 | each CPU identified through `#asm` (`cpuid`, `mrs` of `CONTROL`/`PRIMASK`/`MSP`/`MSPLIM`, `csrr` of the machine ID CSRs) and each chip through its ID registers (the MCX N947's SYSCON IDs, the ESP32-C6's MAC from eFuse), a CRC-32 table made by `#run` and checked by `#assert` while compiling, `#run,host` |
| `monitor` | Linux, MCX N947, ESP32-C6 | an interactive console (the `Console` and `String` modules): `peek` / `poke` registers, `led`, `uptime`, `sum`, `quit`; `echo on` for serial terminals |
| `sdl3_2d` | Linux (`sdl3`) | SDL3 window + 2D renderer, keyboard/event loop, `#Context` inside an SDL `#c_call` log callback (`--frames N` for headless runs) |
| `sdl3_gl` | Linux (`sdl3`) | SDL3 + OpenGL 3.3 Core Profile: `gl_load(SDL_GL_GetProcAddress)`, GLSL shaders, VAO/VBO, rotating triangle with `Math`'s `Quaternion` and `Matrix4` |
| `sdl3_vulkan` | Linux (`sdl3`, `vulkan`) | SDL3 + dynamic Vulkan (`LINK_VULKAN = false`, zero link-time dependency on `libvulkan`), `SDL_Vulkan_CreateSurface`, physical device and queue-family inspection (`--headless` supported) |
| `freetype_ascii` | Linux (`freetype2`) | FreeType 2 TrueType/OpenType glyph rasterization rendered as terminal ASCII art |
| `rtos/freertos`, `rtos/zephyr` | MCX N947 (FreeRTOS / Zephyr) | Jai in an RTOS application (the same `rtos/app.jai` in both): Jai's `main` as the application's, Jai calling the RTOS (`xTaskCreate`, `vTaskDelay`, `printk`, ...) and the C side, a C task calling `#program_export` procedures, the `Thread` module over RTOS tasks (an LED thread per colour, a `Mutex`, a `Semaphore`), and two threads checking that each task keeps its own context while the RTOS switches between them every millisecond; exits 0 when every check passed |

## RTOS Examples

The RTOS examples are standalone CMake projects (a FreeRTOS application with its
startup code, `FreeRTOSConfig.h`, and a linker script, which fetches the
FreeRTOS kernel; a Zephyr application with the ojay module), built by
`examples/CMakeLists.txt` as external projects: targets `rtos_freertos-mcxn947`
and `rtos_zephyr-mcxn947`, with `run-` (program, run, show the console:
`tools/run_mcxn947.py --flash --uart`) and `flash-` targets.

Options:
* `-DFREERTOS_KERNEL_PATH=`: use a local FreeRTOS-Kernel checkout instead of
  fetching one.
* `-DZEPHYR_BASE=`: path to a Zephyr tree (default `$ZEPHYR_BASE`, else
  `~/zephyrproject/zephyr`; without one the Zephyr example is skipped).
* `-DZEPHYR_PYTHON=`: Python interpreter with Zephyr's packages (default: the
  workspace's `.venv`).
* Without the Zephyr SDK, Zephyr builds with `arm-none-eabi-gcc`
  (`ZEPHYR_TOOLCHAIN_VARIANT=cross-compile`).

Each RTOS example also builds on its own:

```sh
cmake -S examples/rtos/freertos -B build-freertos -G Ninja && ninja -C build-freertos run
west build -b frdm_mcxn947/mcxn947/cpu0 examples/rtos/zephyr      # (-- -DOJAY=<ojay build or prefix>)
tools/run_mcxn947.py --flash --uart build/zephyr/zephyr.elf
```

## FRDM-MCXN947 Support (`frdm_mcxn947.jai`)

`frdm_mcxn947.jai` is the FRDM-MCXN947 support the MCX examples `#load`: the LED
pins, peripheral clocks and resets, the NVIC, the RAM vector table
(`set_interrupt_handler`), and the MRT. Interrupt handlers are `#c_call`
procedures (the Cortex-M saves the caller-saved registers on exception entry);
they have no context, so what they call must be `#c_call` too (`read`, `write`,
`led_set`, `led_toggle`, `mrt_acknowledge`). On the board the MRT's clock and
the core clock (SysTick) were found to differ by 0.1% to 1% depending on how the
program was started.

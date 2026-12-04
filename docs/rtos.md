# Running under an RTOS (FreeRTOS, Zephyr)

Jai code can be part of a FreeRTOS or Zephyr application on a Cortex-M33
(verified on the FRDM-MCXN947; `examples/rtos` has one of each — see
[Examples](examples.md)). The code is compiled with `ojay-arm32 --os freertos`
or `--os zephyr`, which sets `OS` (`.FREERTOS`, `.ZEPHYR`) and the context's
lowering, and the object is linked into the C application with the RTOS runtime
and the RTOS glue:

| From `lib/ojay/` | What it is |
|------------------|------------|
| `libojayrt_arm32_freertos.a`, `libojayrt_arm32_zephyr.a` | the Cortex-M runtime without the startup code: no vector table, reset or fault handlers, PendSV / SysTick, `memcpy` and friends (the RTOS and its C library have them; weak `__aeabi_mem*` over the C library's are there for C libraries that lack them) |
| `rtos/ojay_rtos.h` | what the runtime and the `Thread` module need from the RTOS: heap, scheduler lock, clock, sleep, tasks, mutexes, semaphores (and a console) |
| `rtos/freertos/ojay_freertos.c`, `ojay_freertos.h` | that over FreeRTOS: compile the `.c` with the application, include the `.h` at the end of `FreeRTOSConfig.h` |
| `rtos/zephyr/` | a Zephyr module (`EXTRA_ZEPHYR_MODULES`, `CONFIG_OJAY=y`) holding that over Zephyr: it links the runtime, turns on what the Jai code needs, and defines `ojay_target_jai` |
| `cmake/ojay.cmake` | `ojay_target_jai(<target> <file.jai> [ARCH ...] [OS ...] [OPTIONS ...])` and the runtimes as `ojay::rt_<name>` (also through `find_package(ojay)`; see [Installing](building.md#installing)) |

## FreeRTOS Application Setup

From `examples/rtos/freertos/CMakeLists.txt`:

```cmake
include(<ojay>/lib/ojay/cmake/ojay.cmake)
add_executable(app startup.c main.c ${OJAY_LIB}/rtos/freertos/ojay_freertos.c)
ojay_target_jai(app app.jai OS freertos)
target_link_libraries(app PRIVATE freertos_kernel freertos_config ojay::rt_arm32_freertos m)
```

```c
/* FreeRTOSConfig.h */
#define configNUM_THREAD_LOCAL_STORAGE_POINTERS 1   /* the Jai context's */
#include "ojay_freertos.h"                          /* the task-switch hooks */
```

FreeRTOS needs `configSUPPORT_DYNAMIC_ALLOCATION`, `configUSE_MUTEXES`,
`configUSE_COUNTING_SEMAPHORES`, `INCLUDE_xTaskGetSchedulerState`,
`INCLUDE_uxTaskPriorityGet`, and `INCLUDE_vTaskDelete`; the glue checks those
it can.

## Zephyr Application Setup

From `examples/rtos/zephyr`:

```cmake
list(APPEND EXTRA_ZEPHYR_MODULES <ojay>/lib/ojay/rtos/zephyr)
find_package(Zephyr REQUIRED HINTS $ENV{ZEPHYR_BASE})
project(app)
target_sources(app PRIVATE src/main.c)
ojay_target_jai(app app.jai)                 # (--os zephyr)
```

```ini
# prj.conf
CONFIG_OJAY=y
CONFIG_FPU=y
CONFIG_FP_HARDABI=y      # ojay-arm32 objects use the hard-float ABI
```

With `ZEPHYR_TOOLCHAIN_VARIANT=cross-compile` (e.g. the system's
`arm-none-eabi-gcc` instead of the Zephyr SDK), Zephyr also needs
`CONFIG_TOOLCHAIN_CROSS_COMPILE_SUPPORTS_THREAD_LOCAL_STORAGE=y`.

## How the Pieces Work

* **The context**: Under an RTOS every task may run Jai code, so each has its
  own current context, whether or not the program imports `Thread`. On Zephyr
  the context pointer `__ojay_context` is a thread-local variable
  (`CONFIG_THREAD_LOCAL_STORAGE`, which `CONFIG_OJAY` selects; the code reads it
  through `__aeabi_read_tp`). On FreeRTOS it is a global that the task-switch
  trace hooks (`traceTASK_SWITCHED_OUT` / `_IN`, defined by `ojay_freertos.h`)
  save into the outgoing task's thread-local storage pointer and load from the
  incoming one's (`OJAY_FREERTOS_TLS_INDEX`, default `0`); a task that has none
  yet starts with the default context (`__ojay_default_context`). A `#c_call`
  procedure called from C still has no context of its own: it pushes one that
  Jai code saved (`push_context saved { ... }`) or a fresh `#Context`, and that
  push stays in its task.
* **The heap**: The default allocator is the RTOS's heap (`pvPortMalloc` /
  `k_malloc`, which are thread-safe; each block has an 8-byte header with its
  size, for `realloc`). Running out of memory stops the program, as on bare
  metal. Separate heaps (`CREATE_HEAP`) take their chunks from it. The Zephyr
  module makes the system heap at least `CONFIG_OJAY_HEAP_SIZE` bytes (default
  32 KB).
* **Scheduler lock**: What the runtime must not have interrupted (its heap
  bookkeeping, a line of `print` output) runs under the RTOS's scheduler lock
  (`vTaskSuspendAll`, `k_sched_lock`; nothing in an interrupt handler or before
  FreeRTOS's scheduler starts).
* **The console**: On FreeRTOS, the runtime's own, chosen by the linker script
  as on bare metal (on the FRDM-MCXN947 `__ojay_console_mcxn947 = 1;`: LPUART4,
  the MCU-Link's virtual COM port; console input needs the application's vector
  table to send IRQ 39 to `__ojay_mcx_uart_irq`), or the program's
  `__ojay_console_write`. On Zephyr it is Zephyr's console UART
  (`zephyr,console`, polled), shared with `printk`. Stderr is marked as on bare
  metal. A read waits by sleeping in the RTOS (the other tasks run). There is no
  semihosting (so no `File` module).
* **`exit`**: Stops the whole program: interrupts off, then the `__ojay_exited`
  loop with `r0 = 0xE417C0DE` and `r1` = the status, as on bare metal without a
  debugger (`tools/run_mcxn947.py --uart` reads the status from there).
* **The `Thread` module**: A thread is an RTOS task (FreeRTOS: `xTaskCreate`;
  Zephyr: `k_thread_create`, its stack from `k_thread_stack_alloc`) with
  `stack_size` bytes of stack, at the priority of the task that starts it.
  `Mutex` and `Semaphore` are the RTOS's, and the waits block in the RTOS with
  their timeouts in its ticks. The RTOS schedules the threads, so they are
  preemptive; `thread_set_time_slice(ms)` sets Zephyr's time slice
  (`CONFIG_TIMESLICING`) and does nothing on FreeRTOS, which slices equal
  priorities at every tick (`configUSE_TIME_SLICING`).
* **Entry point and C calls**: Jai's `main` may be the application's (Zephyr
  calls `main` in its main thread; on FreeRTOS `main` starts the scheduler), or
  the C side keeps `main` and calls `#program_export` procedures. Jai calls the
  RTOS's functions with `#foreign` (`xTaskCreate`, `vTaskDelay`, Zephyr's
  `printk`); Zephyr's API that is C macros or inline functions (devicetree,
  GPIO, `k_msleep`) goes through a C function.
* **Porting**: A port to another RTOS implements `rtos/ojay_rtos.h`.

// Jai under an RTOS on the FRDM-MCXN947: the program of both projects in
// examples/rtos/, compiled with `ojay-arm32 --os freertos` (freertos/) or
// `--os zephyr` (zephyr/) and linked into a C application.
//
// What it shows:
//  * Jai's main is the application's main. Zephyr calls it in its main
//    thread; on FreeRTOS it creates the first task and starts the scheduler.
//  * Jai calls the RTOS directly through #foreign: FreeRTOS's xTaskCreate,
//    vTaskDelay, xPortGetFreeHeapSize; Zephyr's printk (C varargs) and
//    sys_kernel_version_get. It also calls the C side: on Zephyr the LEDs
//    and sleeping, through main.c, because Zephyr's GPIO API, devicetree and
//    k_msleep are C macros and inline functions. On FreeRTOS it drives the
//    LEDs by their registers (../frdm_mcxn947.jai).
//  * C calls Jai: a task written in C (c_worker in main.c) calls the
//    #program_export procedures jai_crc32 and jai_c_report. A #c_call
//    procedure has no context, so jai_c_report pushes one that main saved
//    for it, with its own temporary storage.
//  * The Thread module over the RTOS: a thread per LED colour, two threads
//    that check their context while the RTOS preempts them, a Mutex and a
//    Semaphore.
//  * Every task has its own context (Zephyr: thread-local storage; FreeRTOS:
//    the task-switch hooks). The checkers push contexts for a second while
//    the RTOS switches tasks every millisecond, and count how often they
//    saw another task's context. The count is 0.
//
// It runs for about two seconds, prints a summary and exits: status 0 if
// every check passed. Without a debugger it keeps running on the board until
// the exit, with the console on the MCU-Link's virtual COM port.

#import "Basic";
#import "Thread";

RUN_MS :: 2000;          // how long the LEDs blink
C_TASK_USER_INDEX :: 99; // context.user_index in what C's task calls

// ------------------------------------------------------------ the RTOS and the C side

app :: #system_library "libc";   // (the application's C functions, found at link time)
start_c_worker :: () #foreign app;   // main.c: starts the C task, c_worker

#if OS == .FREERTOS {
    #load "../frdm_mcxn947.jai";     // LEDs by their registers; clock_ms

    RTOS :: "FreeRTOS";
    freertos :: #system_library "libc";
    Task_Function :: #type (arg: *void) #c_call;
    // BaseType_t and UBaseType_t are 32 bits; configSTACK_DEPTH_TYPE is uint32_t (FreeRTOSConfig.h).
    xTaskCreate :: (code: Task_Function, name: *u8, stack_words: u32, arg: *void, priority: u32,
                    created: **void) -> s32 #foreign freertos;
    vTaskStartScheduler :: () #foreign freertos;
    vTaskDelay :: (ticks: u32) #foreign freertos;
    uxTaskGetNumberOfTasks :: () -> u32 #foreign freertos;
    xPortGetFreeHeapSize :: () -> u32 #foreign freertos;
    xPortGetMinimumEverFreeHeapSize :: () -> u32 #foreign freertos;

    sleep_ms :: (ms: s32) { vTaskDelay(cast(u32) ms); }   // (configTICK_RATE_HZ is 1000)
    set_led :: (led: s32, on: bool) { led_set(cast(Led) led, on); }
} else {
    #assert OS == .ZEPHYR, "compile with ojay-arm32 --os freertos or --os zephyr";

    RTOS :: "Zephyr";
    zephyr :: #system_library "libc";
    printk :: (format: *u8, args: ..) #foreign zephyr;
    sys_kernel_version_get :: () -> u32 #foreign zephyr;

    app_sleep_ms :: (ms: s32) #foreign app;
    app_led_set :: (led: s32, on: bool) #foreign app;
    sleep_ms :: (ms: s32) { app_sleep_ms(ms); }
    set_led :: (led: s32, on: bool) { app_led_set(led, on); }

    runtime :: #system_library "libc";
    __ojay_clock_ms :: () -> u64 #foreign runtime;   // the runtime's clock: k_uptime_get here
    clock_ms :: () -> u64 { return __ojay_clock_ms(); }
}

// ------------------------------------------------------------ main

main :: () {
    print("\nJai on % (ojay-arm32 --os %), FRDM-MCXN947\n", RTOS, ifx OS == .FREERTOS then "freertos" else "zephyr");
    #if OS == .ZEPHYR {
        v := sys_kernel_version_get();
        printk("printk, called from Jai: Zephyr %u.%u.%u\n", (v >> 24) & 0xFF, (v >> 16) & 0xFF, (v >> 8) & 0xFF);
    }

    // The context that the procedures C's task calls push: a copy of this
    // one with its own temporary storage (C's task runs alongside the others).
    c_context = context;
    c_context.temporary_storage = *c_temporary_storage;
    c_context.user_index = C_TASK_USER_INDEX;
    init(*c_done);

    #if OS == .FREERTOS {
        init_leds();
        // FreeRTOS's main starts the scheduler, which never returns: the demo
        // runs in a task of its own (at priority 2, as C's task), in a copy
        // of this context.
        main_context = context;
        xTaskCreate(demo_task, "demo", 1024, null, 2, null);
        start_c_worker();
        vTaskStartScheduler();
    } else {
        start_c_worker();
        demo();   // (in Zephyr's main thread)
    }
}

#if OS == .FREERTOS {
    main_context: Context;
    demo_task :: (arg: *void) #c_call {
        push_context main_context { demo(); }
    }

    // What FreeRTOSConfig.h's configASSERT, the FreeRTOS hooks and the fault
    // handlers in main.c / startup.c call: the C side has no console of its
    // own, so Jai prints the message (through the ojay runtime's UART), then
    // stops the program.
    jai_panic :: (what: *u8, detail: s32) #c_call #program_export "jai_panic" {
        push_context c_context {
            print("\n*** %: %\n", to_string(what), detail);
            exit(134);
        }
    }
}

// ------------------------------------------------------------ the demo

Blinker :: struct {
    led: s32;
    name: string;
    half_period_ms: s32;
    toggles: int;
}

Checker :: struct {
    id: u32;
    rounds: int;
    switched: int;     // rounds in which the other checker ran
    mismatches: int;   // times it saw a context that was not its own
}

blinkers: [3] Blinker;
checkers: [2] Checker;
finished: Semaphore;    // each thread signals it once, when done
last_checker: u32;      // the checker that started a round last
totals_mutex: Mutex;
total_toggles: int;     // under totals_mutex

demo :: () {
    init(*finished);
    init(*totals_mutex);
    thread_set_time_slice(1);   // Zephyr: switch equal priorities every ms (FreeRTOS does at every tick)

    blinkers[0] = .{0, "red", 60, 0};
    blinkers[1] = .{1, "green", 100, 0};
    blinkers[2] = .{2, "blue", 165, 0};
    threads: [5] Thread;
    for * blinkers {
        thread_init(*threads[it_index], blink);
        threads[it_index].data = it;
        thread_start(*threads[it_index]);
    }
    for * checkers {
        it.id = cast(u32) it_index + 1;
        t := *threads[3 + it_index];
        thread_init(t, check_context);
        t.data = it;
        t.starting_context.user_index = it.id;   // (each starts in a context of its own)
        thread_start(t);
    }

    for 1..threads.count  wait_for(*finished);
    for * threads  thread_deinit(it);
    if !wait_for(*c_done, 5000)  print("C's task did not finish\n");

    ok := true;
    print("\nThreads (the Thread module over % tasks):\n", RTOS);
    for blinkers  print("  % LED: % toggles every % ms\n", it.name, it.toggles, it.half_period_ms);
    print("  toggles in all (under a Mutex): %\n", total_toggles);
    for checkers {
        print("  checker %: % context pushes, % held while the other checker ran; % saw another task's context\n",
              it.id, it.rounds, it.switched, it.mismatches);
        if it.mismatches != 0 || it.switched == 0  ok = false;
    }
    print("C's task: % calls into Jai, crc32 % (expected %), % saw another context\n",
          c_calls, hex(c_crc), hex(EXPECTED_CRC), c_mismatches);
    if c_calls != C_ROUNDS || c_crc != EXPECTED_CRC || c_mismatches != 0  ok = false;
    #if OS == .FREERTOS {
        print("FreeRTOS: % tasks, heap % bytes free (at least % all along)\n",
              uxTaskGetNumberOfTasks(), xPortGetFreeHeapSize(), xPortGetMinimumEverFreeHeapSize());
    }
    print("%\n", ifx ok then "all checks passed" else "CHECKS FAILED");
    exit(ifx ok then 0 else 1);
}

// Blinks its LED for RUN_MS, sleeping in the RTOS between toggles.
blink :: (thread: *Thread) -> s64 {
    b := cast(*Blinker) thread.data;
    stop := clock_ms() + RUN_MS;
    on := false;
    while clock_ms() < stop {
        on = !on;
        set_led(b.led, on);
        b.toggles += 1;
        sleep_ms(b.half_period_ms);
    }
    set_led(b.led, false);
    lock(*totals_mutex);
    total_toggles += b.toggles;
    unlock(*totals_mutex);
    signal(*finished);
    return 0;
}

// For RUN_MS / 2 pushes contexts of its own, each held until the clock
// ticks, checking that it still sees its own. The time slices (1 ms) end
// inside many of them, and the RTOS runs the other checker meanwhile, which
// pushes contexts of its own.
check_context :: (thread: *Thread) -> s64 {
    c := cast(*Checker) thread.data;
    stop := clock_ms() + RUN_MS / 2;
    while clock_ms() < stop {
        mine := c.id * 1000 + cast(u32) (c.rounds % 1000);
        ctx := context;
        ctx.user_index = mine;
        push_context ctx {
            last_checker = c.id;
            t := clock_ms();
            while clock_ms() == t {}
            if last_checker != c.id  c.switched += 1;   // (the other one ran meanwhile)
            if context.user_index != mine  c.mismatches += 1;
        }
        if context.user_index != c.id  c.mismatches += 1;
        c.rounds += 1;
    }
    signal(*finished);
    return 0;
}

// "0x" and 8 hex digits, in temporary storage.
hex :: (x: u32) -> string {
    DIGITS :: "0123456789abcdef";
    s := tprint("0x00000000");
    for 0..7  s[9 - it] = DIGITS[(x >> (4 * it)) & 0xF];
    return s;
}

// ------------------------------------------------------------ what C calls

C_ROUNDS :: 4;  // (c_worker in main.c calls jai_c_report this often)
EXPECTED_CRC :: #run crc32_of("The quick brown fox jumps over the lazy dog");
#assert EXPECTED_CRC == 0x414F_A339;   // (the table is checked while compiling)

c_context: Context;
c_temporary_storage: Temporary_Storage;
c_done: Semaphore;
c_calls: int;
c_crc: u32;
c_mismatches: int;

// CRC-32 (IEEE 802.3) of `count` bytes, with a table made at compile time.
// Needs no context, so C can call it from anywhere (an interrupt handler too).
jai_crc32 :: (data: *u8, count: s32) -> u32 #c_call #program_export "jai_crc32" {
    c: u32 = 0xFFFF_FFFF;
    for i: 0..count - 1  c = CRC_TABLE[(c ^ data[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

// C's task reports a round. It runs in C's task, in the context main saved
// for it (its own temporary storage, user_index C_TASK_USER_INDEX), and
// signals c_done after the last round.
jai_c_report :: (round: s32, crc: u32) #c_call #program_export "jai_c_report" {
    push_context c_context {
        c_calls += 1;
        c_crc = crc;
        if context.user_index != C_TASK_USER_INDEX  c_mismatches += 1;
        print("[C task] round %: jai_crc32(...) = % (in Jai: context.user_index %)\n",
              round, hex(crc), context.user_index);
        reset_temporary_storage();
        if round == C_ROUNDS  signal(*c_done);
    }
}

CRC_TABLE :: #run make_crc_table();

make_crc_table :: () -> [256] u32 {
    table: [256] u32;
    for i: 0..255 {
        c := cast(u32) i;
        for 1..8  c = ifx c & 1 then 0xEDB8_8320 ^ (c >> 1) else c >> 1;
        table[i] = c;
    }
    return table;
}

crc32_of :: (s: string) -> u32 {
    c: u32 = 0xFFFF_FFFF;
    for i: 0..s.count - 1  c = CRC_TABLE[(c ^ s[i]) & 0xFF] ^ (c >> 8);
    return ~c;
}

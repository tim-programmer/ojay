// Threads on bare metal, on the FRDM-MCXN947: each colour of the RGB LED
// blinks in a thread of its own, at its own rate, while another thread does
// some number crunching (counting primes) that keeps the CPU busy.
//
// Round 1 is cooperative (the default on bare metal): the cruncher has to
// call thread_yield now and then, or the blinkers would not run at all.
// Round 2 turns on time slicing: the runtime's SysTick switches threads every
// millisecond, so the cruncher never yields and the blinkers still keep time.
// Each blinker measures how late its wake-ups are; main collects the results
// under a Mutex and waits for the threads with a Semaphore.
//
// Shows: the Thread module on bare metal (thread_init/start/deinit,
// thread_yield, thread_set_time_slice, Mutex, Semaphore with a timeout),
// threads with their own stacks and contexts.

#load "frdm_mcxn947.jai";
#import "Thread";

ROUND_MS :: 3000;

Blinker :: struct {
    led: Led;
    period_ms: u64;
    toggles: int;
    worst_late_ms: u64;
}

Results :: struct {
    mutex: Mutex;
    done: Semaphore;       // signalled by each thread as it finishes
    lines: [..] string;    // under the mutex
}

results: Results;
stop_at: u64;              // when the threads of a round finish
cooperative: bool;         // round 1: the cruncher yields

report :: (line: string) {
    lock(*results.mutex);
    array_add(*results.lines, line);
    unlock(*results.mutex);
    signal(*results.done);
}

// Sleeps until `deadline`, letting the other threads run. (Waits in the
// Thread module, like wait_for with a timeout, would do the same.)
sleep_until :: (deadline: u64) {
    while clock_ms() < deadline  thread_yield();
}

blinker :: (thread: *Thread) -> s64 {
    b := cast(*Blinker) thread.data;
    wake := clock_ms();
    while wake + b.period_ms < stop_at {
        wake += b.period_ms;
        sleep_until(wake);
        late := clock_ms() - wake;
        if late > b.worst_late_ms  b.worst_late_ms = late;
        led_toggle(b.led);
        b.toggles += 1;
    }
    led_set(b.led, false);
    report(sprint("  % every % ms: % toggles, at most % ms late (thread %)",
                  b.led, b.period_ms, b.toggles, b.worst_late_ms, context.thread_index));
    return 0;
}

cruncher :: (thread: *Thread) -> s64 {
    primes := 0;
    n := 2;
    while clock_ms() < stop_at {
        is_prime := true;
        d := 2;
        while d * d <= n {
            if n % d == 0 { is_prime = false; break; }
            d += 1;
        }
        if is_prime  primes += 1;
        n += 1;
        if cooperative && n % 500 == 0  thread_yield();
    }
    report(sprint("  cruncher: % primes below %", primes, n));
    return 0;
}

run_round :: (title: string, slice_ms: s32) {
    print("%\n", title);
    cooperative = slice_ms == 0;
    thread_set_time_slice(slice_ms);
    stop_at = clock_ms() + ROUND_MS;

    blinkers := Blinker.[ .{led = .RED, period_ms = 100}, .{led = .GREEN, period_ms = 170},
                          .{led = .BLUE, period_ms = 290} ];
    threads: [4] Thread;
    for * blinkers {
        thread_init(*threads[it_index], blinker);
        threads[it_index].data = it;
    }
    thread_init(*threads[3], cruncher);
    for * threads  thread_start(it);

    // Every thread signals once; a timeout here would mean one got stuck.
    for 1..threads.count {
        if !wait_for(*results.done, ROUND_MS + 1000) {
            print("a thread did not finish\n");
            exit(1);
        }
    }
    for * threads  thread_deinit(it);
    for results.lines  print("%\n", it);
    for results.lines  free(it);
    array_reset(*results.lines);
    thread_set_time_slice(0);
}

main :: () {
    init_leds();
    init(*results.mutex);
    init(*results.done);
    run_round("round 1: cooperative, the cruncher yields every 500 numbers", 0);
    run_round("round 2: 1 ms time slices, the cruncher never yields", 1);
}

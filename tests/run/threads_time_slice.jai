// Threads with time slicing (bare metal: thread_set_time_slice; Linux
// threads are preemptive anyway): threads that never yield still take turns,
// a Mutex and a Semaphore keep their data right while the threads are
// switched at any instruction (the heap and print too), and timed waits end
// after their time even while another thread never yields.
// SKIP: static
#import "Basic";
#import "Thread";

stop: s32;
spins: s64;

// Runs until told to stop, never yielding.
spinner :: (thread: *Thread) -> s64 {
    while atomic_add(*stop, 0) == 0  atomic_add(*spins, 1);
    return 0;
}

Shared :: struct {
    mutex: Mutex;
    total: s64;          // under the mutex
    atomic_total: s64;
    blocks_ok: s64;      // under the mutex
}

ROUNDS :: 2000;

// Increments total under the mutex in a way that loses updates unless the
// mutex works (the read and the write are apart), and allocates, fills and
// checks blocks from the heap meanwhile.
worker :: (thread: *Thread) -> s64 {
    shared := cast(*Shared) thread.data;
    for 1..ROUNDS {
        lock(*shared.mutex);
        v := shared.total;
        for 1..20  atomic_add(*spins, 0);  // (a window for a switch)
        shared.total = v + 1;
        unlock(*shared.mutex);
        atomic_add(*shared.atomic_total, 1);
        if it % 100 == 0 {
            block := cast(*u8) alloc(64 + it % 300);
            for i: 0..63  block[i] = cast(u8) (thread.index + i);
            for 1..20  atomic_add(*spins, 0);
            ok := true;
            for i: 0..63  if block[i] != cast(u8) (thread.index + i)  ok = false;
            free(block);
            if ok {
                lock(*shared.mutex);
                shared.blocks_ok += 1;
                unlock(*shared.mutex);
            }
        }
    }
    return 0;
}

items: Semaphore;
consumed: s64;

consumer :: (thread: *Thread) -> s64 {
    for 1..50  if wait_for(*items)  consumed += 1;
    return 0;
}

main :: () {
    thread_set_time_slice(2);

    // A thread that never yields, and a main thread that waits for it
    // without yielding either.
    t: Thread;
    thread_init(*t, spinner);
    thread_start(*t);
    while atomic_add(*spins, 0) < 1000 {}
    print("the spinner ran while main never yielded\n");

    // A timed wait ends on time although the spinner never yields.
    never: Semaphore;
    init(*never);
    print("timed wait: %\n", wait_for(*never, 20));
    print("thread_is_done(spinner, 10): %\n", thread_is_done(*t, 10));
    atomic_swap(*stop, 1);
    print("thread_is_done(spinner, -1): %\n", thread_is_done(*t, -1));
    thread_deinit(*t);

    // Three workers sharing a mutex, a counter and the heap.
    shared: Shared;
    init(*shared.mutex);
    workers: [3] Thread;
    for * workers {
        thread_init(it, worker);
        it.data = *shared;
        thread_start(it);
    }
    for * workers  thread_deinit(it);
    print("total % (want %), atomic %, blocks checked %\n", shared.total, 3 * ROUNDS, shared.atomic_total,
          shared.blocks_ok);

    // A consumer waiting on a semaphore that main signals.
    init(*items);
    c: Thread;
    thread_init(*c, consumer);
    thread_start(*c);
    for 1..50  signal(*items);
    thread_deinit(*c);
    print("consumed %\n", consumed);

    thread_set_time_slice(0);
    print("done\n");
}

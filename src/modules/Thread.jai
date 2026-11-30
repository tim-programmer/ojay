// Module Thread: threads, mutexes and semaphores, after Jai's module of the
// same name. Importing it makes the context per thread: each thread starts in
// a copy of the context thread_init was called in, with its own temporary
// storage and thread_index.
//
// On Linux the threads are POSIX threads (through the C library). On bare
// metal (OS == .NONE) they are tasks on the one core, cooperative unless the
// program turns on time slicing (thread_set_time_slice): a thread runs until
// it yields (thread_yield, or waiting in thread_is_done, lock or wait_for),
// or with time slicing until its slice is over, and the others take turns in
// the order they were started. Each has a stack of its own
// (Thread.stack_size bytes, from the allocator thread_init was called with);
// the runtime switches stacks and the current context with them. The waits'
// timeouts are measured with the runtime's clock (milliseconds).
//
// Under an RTOS (OS == .FREERTOS or .ZEPHYR: ojay-arm32 --os freertos|zephyr)
// a thread is an RTOS task at the priority of the task that starts it, with
// a stack of Thread.stack_size bytes from the RTOS; Mutex and Semaphore are
// the RTOS's, and the waits block in the RTOS (timeouts in its ticks). The
// runtime's RTOS glue (runtime/rtos/) does the calls. The RTOS schedules the
// threads (preemptively, by priority); thread_set_time_slice sets Zephyr's
// time slice (CONFIG_TIMESLICING) and does nothing on FreeRTOS, which slices
// equal priorities at every tick.

#import "Basic";

#assert OS == .LINUX || OS == .NONE || OS == .FREERTOS || OS == .ZEPHYR, "the Thread module needs Linux (POSIX threads), bare metal (cooperative tasks) or an RTOS (FreeRTOS, Zephyr)";

Thread_Proc :: #type (thread: *Thread) -> s64;

// The stack size bare-metal threads get unless thread_init is told otherwise.
DEFAULT_THREAD_STACK_SIZE :: 4096;

#if OS == .LINUX {

Thread :: struct {
    proc: Thread_Proc;
    data: *void;              // for the procedure
    index: u32;               // its context.thread_index
    result: s64;              // what proc returned (once it is done)

    starting_context: Context;
    temporary_storage: Temporary_Storage;
    stack_size: s64;          // used on bare metal only
    handle: u64;              // pthread_t
    started: bool;
    joined: bool;
}

} else #if OS == .FREERTOS || OS == .ZEPHYR {

Thread :: struct {
    proc: Thread_Proc;
    data: *void;              // for the procedure
    index: u32;               // its context.thread_index
    result: s64;              // what proc returned (once it is done)

    starting_context: Context;
    temporary_storage: Temporary_Storage;
    stack_size: s64;          // bytes of stack (set by thread_init; may be changed before thread_start)
    task: *void;              // the RTOS glue's task (thread_start; thread_deinit frees it)
    started: bool;
    joined: bool;
}

} else {

Thread :: struct {
    proc: Thread_Proc;
    data: *void;              // for the procedure
    index: u32;               // its context.thread_index
    result: s64;              // what proc returned (once it is done)

    starting_context: Context;
    temporary_storage: Temporary_Storage;
    stack_size: s64;          // bytes of stack (set by thread_init; may be changed before thread_start)
    stack: *u8;               // allocated by thread_start, freed by thread_deinit
    saved_sp: *void;          // the stack pointer while it is not running
    next: *Thread;            // the next one in the run ring
    started: bool;
    done: bool;
    waiting: bool;            // in thread_is_done, lock or wait_for without a timeout
}

}

// Prepares `thread` to run `proc` (thread_start starts it). The thread's
// context is a copy of the current one, with its own temporary storage.
// `stack_size` matters on bare metal only (Linux threads get the system's
// default stack).
thread_init :: (thread: *Thread, proc: Thread_Proc, temporary_storage_size: s32 = 16384,
                stack_size: s32 = DEFAULT_THREAD_STACK_SIZE) -> bool {
    thread.* = .{};
    thread.proc = proc;
    thread.index = cast(u32) atomic_add(*next_thread_index, 1);
    thread.starting_context = context;
    thread.temporary_storage.page_size = temporary_storage_size;
    thread.starting_context.temporary_storage = *thread.temporary_storage;
    thread.starting_context.thread_index = thread.index;
    thread.stack_size = stack_size;
    return true;
}

// ------------------------------------------------------------------ atomics

// On 1-, 2-, 4- and 8-byte values: integers, enums, distinct types of them
// and (atomic_swap, compare_and_swap) pointers. The runtime does them with the
// target's atomic instructions; 64-bit values on the 32-bit microcontrollers
// (which have no 64-bit atomic access) with interrupts masked.

// Adds `delta` to the integer at `p` as one indivisible step (wrapping
// around); returns the old value.
atomic_add :: (p: *$T, delta: T) -> T #modify { return atomic_kind(T, false), "atomic_add needs an integer of 1, 2, 4 or 8 bytes"; } {
    #if size_of(T) == 1       r := __ojay_atomic_add8(cast(*u8) p, (cast(*u8) *delta).*);
    else #if size_of(T) == 2  r := __ojay_atomic_add16(cast(*u16) p, (cast(*u16) *delta).*);
    else #if size_of(T) == 4  r := __ojay_atomic_add32(cast(*u32) p, (cast(*u32) *delta).*);
    else                      r := __ojay_atomic_add64(cast(*s64) p, (cast(*s64) *delta).*);
    return (cast(*T) *r).*;
}

// Stores `value` at `p` as one indivisible step; returns the old value.
atomic_swap :: (p: *$T, value: T) -> T #modify { return atomic_kind(T, true), "atomic_swap needs an integer or pointer of 1, 2, 4 or 8 bytes"; } {
    #if size_of(T) == 1       r := __ojay_atomic_swap8(cast(*u8) p, (cast(*u8) *value).*);
    else #if size_of(T) == 2  r := __ojay_atomic_swap16(cast(*u16) p, (cast(*u16) *value).*);
    else #if size_of(T) == 4  r := __ojay_atomic_swap32(cast(*u32) p, (cast(*u32) *value).*);
    else                      r := __ojay_atomic_swap64(cast(*s64) p, (cast(*s64) *value).*);
    return (cast(*T) *r).*;
}

// Stores `new` at `p` if it holds `old`, as one indivisible step; returns
// whether it did.
compare_and_swap :: (p: *$T, old: T, new: T) -> bool #modify { return atomic_kind(T, true), "compare_and_swap needs an integer or pointer of 1, 2, 4 or 8 bytes"; } {
    #if size_of(T) == 1       return __ojay_atomic_cas8(cast(*u8) p, (cast(*u8) *old).*, (cast(*u8) *new).*) == (cast(*u8) *old).*;
    else #if size_of(T) == 2  return __ojay_atomic_cas16(cast(*u16) p, (cast(*u16) *old).*, (cast(*u16) *new).*) == (cast(*u16) *old).*;
    else #if size_of(T) == 4  return __ojay_atomic_cas32(cast(*u32) p, (cast(*u32) *old).*, (cast(*u32) *new).*) == (cast(*u32) *old).*;
    else                      return __ojay_atomic_cas64(cast(*s64) p, (cast(*s64) *old).*, (cast(*s64) *new).*) == (cast(*s64) *old).*;
}

#scope_file

// Whether the atomics take T: an integer or enum (or a distinct type of one),
// or with `pointers` also a pointer, of 1, 2, 4 or 8 bytes.
atomic_kind :: (t: Type, pointers: bool) -> bool {
    info := cast(*Type_Info) t;
    while info.type == .VARIANT  info = (cast(*Type_Info_Variant) info).variant_of;
    ok := info.type == .INTEGER || info.type == .ENUM || (pointers && info.type == .POINTER);
    size := info.runtime_size;
    return ok && (size == 1 || size == 2 || size == 4 || size == 8);
}

// The runtime's part (runtime/ojay_runtime.c).
atomics_runtime :: #system_library "libc";  // (resolved against the runtime library at link time)
__ojay_atomic_add8 :: (p: *u8, delta: u8) -> u8 #foreign atomics_runtime;
__ojay_atomic_add16 :: (p: *u16, delta: u16) -> u16 #foreign atomics_runtime;
__ojay_atomic_add32 :: (p: *u32, delta: u32) -> u32 #foreign atomics_runtime;
__ojay_atomic_add64 :: (p: *s64, delta: s64) -> s64 #foreign atomics_runtime;
__ojay_atomic_swap8 :: (p: *u8, value: u8) -> u8 #foreign atomics_runtime;
__ojay_atomic_swap16 :: (p: *u16, value: u16) -> u16 #foreign atomics_runtime;
__ojay_atomic_swap32 :: (p: *u32, value: u32) -> u32 #foreign atomics_runtime;
__ojay_atomic_swap64 :: (p: *s64, value: s64) -> s64 #foreign atomics_runtime;
__ojay_atomic_cas8 :: (p: *u8, expected: u8, desired: u8) -> u8 #foreign atomics_runtime;
__ojay_atomic_cas16 :: (p: *u16, expected: u16, desired: u16) -> u16 #foreign atomics_runtime;
__ojay_atomic_cas32 :: (p: *u32, expected: u32, desired: u32) -> u32 #foreign atomics_runtime;
__ojay_atomic_cas64 :: (p: *s64, expected: s64, desired: s64) -> s64 #foreign atomics_runtime;

#scope_export

#if OS == .LINUX {

thread_start :: (thread: *Thread) {
    assert(!thread.started, "thread_start: the thread was started already");
    thread.started = true;
    r := pthread_create(*thread.handle, null, thread_entry, thread);
    assert(r == 0, "thread_start: pthread_create failed");
}

// Whether the thread has finished, waiting up to `milliseconds` for it
// (-1: until it finishes).
thread_is_done :: (thread: *Thread, milliseconds: s32 = 0) -> bool {
    if !thread.started  return false;
    if thread.joined  return true;
    r: s32;
    if milliseconds < 0 {
        r = pthread_join(thread.handle, null);
    } else if milliseconds == 0 {
        r = pthread_tryjoin_np(thread.handle, null);
    } else {
        deadline := deadline_after(milliseconds);
        r = pthread_timedjoin_np(thread.handle, null, *deadline);
    }
    if r == 0  thread.joined = true;
    return thread.joined;
}

// Waits for the thread (if it was started) and frees what it holds.
thread_deinit :: (thread: *Thread) {
    if thread.started && !thread.joined  thread_is_done(thread, -1);
    __free_temporary_storage(*thread.temporary_storage);
}

// Lets other threads run (sched_yield).
thread_yield :: () { sched_yield(); }

// Bare metal and RTOS only: Linux threads are always preemptive (this does nothing).
thread_set_time_slice :: (milliseconds: s32) {}

// ------------------------------------------------------------------ mutexes and semaphores

Mutex :: struct {
    storage: [8] u64;  // pthread_mutex_t
}

init :: (m: *Mutex) { pthread_mutex_init(m, null); }
destroy :: (m: *Mutex) { pthread_mutex_destroy(m); }
lock :: (m: *Mutex) { pthread_mutex_lock(m); }
unlock :: (m: *Mutex) { pthread_mutex_unlock(m); }

Semaphore :: struct {
    storage: [4] u64;  // sem_t
}

init :: (s: *Semaphore, initial_value: s32 = 0) { sem_init(s, 0, cast(u32) initial_value); }
destroy :: (s: *Semaphore) { sem_destroy(s); }
signal :: (s: *Semaphore, count: s32 = 1) { for 1..count  sem_post(s); }
// Waits until the semaphore is signaled (-1: as long as it takes). Returns whether it was.
wait_for :: (s: *Semaphore, milliseconds: s32 = -1) -> bool {
    if milliseconds < 0  return sem_wait(s) == 0;
    deadline := deadline_after(milliseconds);
    return sem_timedwait(s, *deadline) == 0;
}

} else #if OS == .FREERTOS || OS == .ZEPHYR {

// Starts the thread as an RTOS task (at the priority of the running task); it
// may run at once.
thread_start :: (thread: *Thread) {
    assert(!thread.started, "thread_start: the thread was started already");
    assert(thread.stack_size >= 512, "thread_start: the stack size is too small (at least 512 bytes)");
    thread.task = __ojay_rtos_thread_start(thread_entry, thread, cast(s32) thread.stack_size);
    assert(thread.task != null, "thread_start: the RTOS could not make the task (out of memory?)");
    thread.started = true;
}

// Whether the thread has finished, waiting up to `milliseconds` for it
// (-1: until it finishes).
thread_is_done :: (thread: *Thread, milliseconds: s32 = 0) -> bool {
    if !thread.started  return false;
    if thread.joined  return true;
    thread.joined = __ojay_rtos_thread_join(thread.task, milliseconds) != 0;
    return thread.joined;
}

// Waits for the thread (if it was started) and frees what it holds.
thread_deinit :: (thread: *Thread) {
    if thread.started && !thread.joined  thread_is_done(thread, -1);
    if thread.task  __ojay_rtos_thread_free(thread.task);
    thread.task = null;
    __free_temporary_storage(*thread.temporary_storage);
}

// Lets other tasks of the same priority run.
thread_yield :: () { __ojay_rtos_sleep_ms(0); }

// Zephyr: the time slice of preemptible threads of equal priority
// (CONFIG_TIMESLICING; 0: none). FreeRTOS: nothing (configUSE_TIME_SLICING
// slices at every tick).
thread_set_time_slice :: (milliseconds: s32) {
    __ojay_rtos_set_time_slice(cast(u32) ifx milliseconds > 0 then milliseconds else 0);
}

// ------------------------------------------------------------------ mutexes and semaphores

Mutex :: struct {
    handle: *void;  // the RTOS's mutex (FreeRTOS: SemaphoreHandle_t; Zephyr: *k_mutex)
}

init :: (m: *Mutex) {
    m.handle = __ojay_rtos_mutex_create();
    assert(m.handle != null, "init: the RTOS could not make the mutex");
}
destroy :: (m: *Mutex) {
    if m.handle  __ojay_rtos_mutex_destroy(m.handle);
    m.handle = null;
}
lock :: (m: *Mutex) { __ojay_rtos_mutex_lock(m.handle); }
unlock :: (m: *Mutex) { __ojay_rtos_mutex_unlock(m.handle); }

Semaphore :: struct {
    handle: *void;  // the RTOS's counting semaphore (FreeRTOS: SemaphoreHandle_t; Zephyr: *k_sem)
}

init :: (s: *Semaphore, initial_value: s32 = 0) {
    s.handle = __ojay_rtos_semaphore_create(initial_value);
    assert(s.handle != null, "init: the RTOS could not make the semaphore");
}
destroy :: (s: *Semaphore) {
    if s.handle  __ojay_rtos_semaphore_destroy(s.handle);
    s.handle = null;
}
// (Interrupt handlers may signal.)
signal :: (s: *Semaphore, count: s32 = 1) { __ojay_rtos_semaphore_signal(s.handle, count); }
// Waits until the semaphore is signaled, up to `milliseconds` (-1: as long
// as it takes). Returns whether it was.
wait_for :: (s: *Semaphore, milliseconds: s32 = -1) -> bool {
    return __ojay_rtos_semaphore_wait(s.handle, milliseconds) != 0;
}

} else {

// Adds the thread to the run ring; it first runs when the running thread
// next yields (or its time slice is over).
thread_start :: (thread: *Thread) {
    assert(!thread.started, "thread_start: the thread was started already");
    assert(thread.stack_size >= 1024, "thread_start: the stack size is too small (at least 1024 bytes)");
    start_scheduler();
    thread.stack = alloc(thread.stack_size, thread.starting_context.allocator);
    assert(thread.stack != null, "thread_start: no memory for the thread's stack");
    guard := cast(*u32) thread.stack;
    for i: 0..STACK_GUARD / 4 - 1  guard[i] = STACK_CANARY;
    thread.saved_sp = __ojay_task_stack_init(thread.stack + thread.stack_size, thread_entry, thread);
    thread.started = true;
    __ojay_preempt_off();
    last := current;  // (the ring's end: the threads run in the order they were started)
    while last.next != current  last = last.next;
    thread.next = current;
    last.next = thread;
    __ojay_preempt_on();
    atomic_add(*events, 1);
}

// Whether the thread has finished, letting the others run first. With
// milliseconds != 0 it waits until the thread finishes, up to that many
// milliseconds (-1: as long as it takes; when no thread can make progress,
// that is an error: a deadlock).
thread_is_done :: (thread: *Thread, milliseconds: s32 = 0) -> bool {
    if !thread.started  return false;
    return wait_until(thread_finished, thread, deadline_after(milliseconds), "thread_is_done");
}

// Waits for the thread (if it was started) and frees what it holds.
thread_deinit :: (thread: *Thread) {
    if thread.started && !thread.done  thread_is_done(thread, -1);
    if thread.stack  free(thread.stack, thread.starting_context.allocator);
    thread.stack = null;
    __free_temporary_storage(*thread.temporary_storage);
}

// Lets the other threads run (each once, in turn) before returning.
thread_yield :: () {
    if !current || current.next == current  return;
    if current != *main_thread  check_stack(current);
    __ojay_task_yield();
}

// Time slicing: with milliseconds > 0, a thread that runs that long without
// yielding is switched out for the next one (the runtime's timer interrupt
// does it). 0 turns it off again: the threads are cooperative (the default).
// With time slicing, the threads share data the way threads on an operating
// system do (with atomics, a Mutex or a Semaphore).
thread_set_time_slice :: (milliseconds: s32) {
    __ojay_set_time_slice(cast(u32) ifx milliseconds > 0 then milliseconds else 0);
}

// ------------------------------------------------------------------ mutexes and semaphores

Mutex :: struct {
    locked: u8;
}

init :: (m: *Mutex) { m.locked = 0; }
destroy :: (m: *Mutex) {}
lock :: (m: *Mutex) {
    while !compare_and_swap(*m.locked, 0, 1)  wait_until(mutex_free, m, -1, "lock");
}
unlock :: (m: *Mutex) {
    atomic_swap(*m.locked, 0);
    atomic_add(*events, 1);
}

Semaphore :: struct {
    count: s64;
}

init :: (s: *Semaphore, initial_value: s32 = 0) { s.count = initial_value; }
destroy :: (s: *Semaphore) {}
signal :: (s: *Semaphore, count: s32 = 1) {
    atomic_add(*s.count, count);  // (interrupt handlers may signal)
    atomic_add(*events, 1);
}
// Waits until the semaphore is signaled, up to `milliseconds` (-1: as long
// as it takes). Returns whether it was.
wait_for :: (s: *Semaphore, milliseconds: s32 = -1) -> bool {
    deadline := deadline_after(milliseconds);
    while true {
        c := s.count;
        if c > 0 {
            if compare_and_swap(*s.count, c, c - 1)  return true;
            continue;
        }
        if !wait_until(semaphore_signaled, s, deadline, "wait_for")  return false;
    }
}

}

#scope_file

next_thread_index: s64 = 1;  // 0 is the main thread

#if OS == .LINUX {

// Where each thread starts (pthread_create's start routine).
thread_entry :: (arg: *void) -> *void #c_call {
    thread := cast(*Thread) arg;
    push_context thread.starting_context {
        thread.result = thread.proc(thread);
    }
    return null;
}

Timespec :: struct {
    seconds: s64;
    nanoseconds: s64;
}
CLOCK_REALTIME :: 0;

deadline_after :: (milliseconds: s32) -> Timespec {
    deadline: Timespec;
    clock_gettime(CLOCK_REALTIME, *deadline);
    deadline.nanoseconds += cast(s64) milliseconds % 1000 * 1_000_000;
    deadline.seconds += cast(s64) milliseconds / 1000 + deadline.nanoseconds / 1_000_000_000;
    deadline.nanoseconds %= 1_000_000_000;
    return deadline;
}

libc :: #system_library "libc";


pthread_create :: (thread: *u64, attr: *void, start: (*void) -> *void #c_call, arg: *void) -> s32 #foreign libc;
pthread_join :: (thread: u64, result: **void) -> s32 #foreign libc;
pthread_tryjoin_np :: (thread: u64, result: **void) -> s32 #foreign libc;
pthread_timedjoin_np :: (thread: u64, result: **void, deadline: *Timespec) -> s32 #foreign libc;
pthread_mutex_init :: (m: *Mutex, attr: *void) -> s32 #foreign libc;
pthread_mutex_destroy :: (m: *Mutex) -> s32 #foreign libc;
pthread_mutex_lock :: (m: *Mutex) -> s32 #foreign libc;
pthread_mutex_unlock :: (m: *Mutex) -> s32 #foreign libc;
sem_init :: (s: *Semaphore, shared: s32, value: u32) -> s32 #foreign libc;
sem_destroy :: (s: *Semaphore) -> s32 #foreign libc;
sem_post :: (s: *Semaphore) -> s32 #foreign libc;
sem_wait :: (s: *Semaphore) -> s32 #foreign libc;
sem_timedwait :: (s: *Semaphore, deadline: *Timespec) -> s32 #foreign libc;
sched_yield :: () -> s32 #foreign libc;
clock_gettime :: (clock: s32, t: *Timespec) -> s32 #foreign libc;

} else #if OS == .FREERTOS || OS == .ZEPHYR {

// Where each thread starts (the RTOS glue's task calls it, then ends the task).
thread_entry :: (arg: *void) #c_call {
    thread := cast(*Thread) arg;
    push_context thread.starting_context {
        thread.result = thread.proc(thread);
    }
}

// The RTOS glue (runtime/rtos/freertos/ojay_freertos.c, runtime/rtos/zephyr/ojay_zephyr.c).
glue :: #system_library "libc";  // (resolved against the application at link time)

__ojay_rtos_thread_start :: (entry: (*void) #c_call, arg: *void, stack_size: s32) -> *void #foreign glue;
__ojay_rtos_thread_join :: (task: *void, milliseconds: s32) -> s32 #foreign glue;
__ojay_rtos_thread_free :: (task: *void) #foreign glue;
__ojay_rtos_sleep_ms :: (milliseconds: u32) #foreign glue;
__ojay_rtos_set_time_slice :: (milliseconds: u32) #foreign glue;
__ojay_rtos_mutex_create :: () -> *void #foreign glue;
__ojay_rtos_mutex_destroy :: (m: *void) #foreign glue;
__ojay_rtos_mutex_lock :: (m: *void) #foreign glue;
__ojay_rtos_mutex_unlock :: (m: *void) #foreign glue;
__ojay_rtos_semaphore_create :: (initial: s32) -> *void #foreign glue;
__ojay_rtos_semaphore_destroy :: (s: *void) #foreign glue;
__ojay_rtos_semaphore_signal :: (s: *void, count: s32) #foreign glue;
__ojay_rtos_semaphore_wait :: (s: *void, milliseconds: s32) -> s32 #foreign glue;

} else {

// The runtime's part (runtime/ojay_runtime.c): the stacks, switching, the
// clock and the preemption lock.
runtime :: #system_library "libc";  // (resolved against the runtime library at link time)

Switch_Hook :: #type (sp: *void, limit: **void) -> *void #c_call;
__ojay_task_stack_init :: (stack_top: *u8, entry: (*void) #c_call, arg: *void) -> *void #foreign runtime;
__ojay_threads_start :: (hook: Switch_Hook) #foreign runtime;
__ojay_task_yield :: () #foreign runtime;
__ojay_set_time_slice :: (milliseconds: u32) #foreign runtime;
__ojay_clock_ms :: () -> u64 #foreign runtime;
__ojay_preempt_off :: () #foreign runtime;
__ojay_preempt_on :: () #foreign runtime;

// The lowest STACK_GUARD bytes of each thread's stack hold STACK_CANARY; the
// stack may not reach them (the Cortex-M33 faults first: its stack limit
// register is set just above them).
STACK_CANARY :: 0xC0DE57AC;
STACK_GUARD :: 256;

stack_limit :: (thread: *Thread) -> *void #c_call {
    if thread == *main_thread  return null;  // (the runtime knows the main stack's)
    return thread.stack + STACK_GUARD;
}

main_thread: Thread;   // the program's own thread (index 0) once threads run
current: *Thread;      // the running thread (null until the first thread_start)
events: s64;           // counts changes that may end a wait (starts, ends, unlocks, signals)

start_scheduler :: () {
    if current  return;
    main_thread.started = true;
    main_thread.next = *main_thread;
    current = *main_thread;
    __ojay_threads_start(switch_threads);
}

// The runtime's switch (a yield, or the end of a time slice): the running
// thread's stack pointer is sp; returns the next thread's (and its stack
// limit). Runs in the exception that switches, with no context.
switch_threads :: (sp: *void, limit: **void) -> *void #c_call {
    from := current;
    from.saved_sp = sp;
    current = from.next;  // (still the next one for a thread that just left the ring)
    limit.* = stack_limit(current);
    return current.saved_sp;
}

// Where each thread starts (on its own stack, as the runtime's switch first
// returns into it). It never returns: when proc is done the thread leaves the
// ring for good.
thread_entry :: (arg: *void) #c_call {
    thread := cast(*Thread) arg;
    push_context thread.starting_context {
        thread.result = thread.proc(thread);
        check_stack(thread);
    }
    __ojay_preempt_off();  // (no switch until it is out of the ring: then none back to it)
    thread.done = true;
    before := thread;
    while before.next != thread  before = before.next;
    before.next = thread.next;
    events += 1;
    __ojay_preempt_on();
    __ojay_task_yield();
    while true {}  // (not reached)
}

// Stops the program if the thread wrote into the guard at the bottom of its
// stack (it overflowed, or nearly).
check_stack :: (thread: *Thread) {
    guard := cast(*u32) thread.stack;
    for i: 0..STACK_GUARD / 4 - 1  if guard[i] != STACK_CANARY {
        write_string("Thread: a thread overflowed its stack (give it a larger stack_size)\n", true);
        exit(1);
    }
}

thread_finished :: (thread: *void) -> bool { return (cast(*Thread) thread).done; }
mutex_free :: (m: *void) -> bool { return (cast(*Mutex) m).locked == 0; }
semaphore_signaled :: (s: *void) -> bool { return (cast(*Semaphore) s).count > 0; }

// The clock time `milliseconds` from now (-1: none, a wait without a timeout).
deadline_after :: (milliseconds: s32) -> s64 {
    if milliseconds < 0  return -1;
    return cast(s64) __ojay_clock_ms() + milliseconds;
}

// Yields until ready(data), or until the clock reaches `deadline` (then
// false; -1: no deadline). A deadline that has passed still lets the others
// run once first. Without a deadline, when a whole round of the other
// threads changed nothing and they are all waiting without one too, nothing
// can make it ready: a deadlock, which stops the program. (A thread in a
// wait with a deadline counts as running: it goes on when the time is up.)
wait_until :: (ready: (data: *void) -> bool, data: *void, deadline: s64, what: string) -> bool {
    if ready(data)  return true;
    me := current;
    if me  me.waiting = deadline < 0;
    ok := true;
    while true {
        seen := events;
        thread_yield();
        if ready(data)  break;
        if deadline >= 0 {
            if cast(s64) __ojay_clock_ms() >= deadline {
                ok = false;
                break;
            }
        } else if events == seen && !others_running(me) {
            write_string(what, true);
            write_string(": deadlock (every thread is waiting)\n", true);
            exit(1);
        }
    }
    if me  me.waiting = false;
    if ok  atomic_add(*events, 1);
    return ok;
}

others_running :: (me: *Thread) -> bool {
    if !me  return false;
    t := me.next;
    while t != me {
        if !t.waiting  return true;
        t = t.next;
    }
    return false;
}

}

# Context and Allocators

```jai
Counter :: struct { allocs: int; }
counting :: (mode: Allocator_Mode, size: s64, old_size: s64, old_memory: *void, data: *void) -> *void {
    if mode == .ALLOCATE  (cast(*Counter) data).allocs += 1;
    return default_allocator_proc(mode, size, old_size, old_memory, null);
}

c: Counter;
ctx := context;
ctx.allocator = .{counting, *c};
push_context ctx {
    node := New(Node);          // alloc, New, NewArray, array_add, sprint,
    s := sprint("%", 1);        // to_c_string and free use context.allocator
}
p := alloc(64, Allocator.{counting, *c});   // or an explicit allocator
t := tprint("x = %", 5);                    // temporary storage
reset_temporary_storage();
```

## `Context` and `push_context`

* `Context` has `allocator`, `logger` / `logger_data` (the default logger writes
  the message to stdout, or stderr for `Log_Flags.ERROR`, adding a newline),
  `log_source_identifier`, `temporary_storage`, `thread_index` (`0` unless the
  `Thread` module gives a thread its own), `user_index`, and `user_data`, plus
  any members added with `#add_context name: T = default;` (at top level, in any
  module).
* `context` is the running procedure's context. Assigning to it or its members
  (`context.allocator = a;`) changes that context, which is the caller's, as in
  Jai.
* `push_context c { ... }` runs the block with a copy of `c` and restores the
  previous context however the block is left: at its end, by `break` /
  `continue`, by `return` (after the block's defers, which still see the pushed
  context), or by a macro's `` `return``.
* `push_allocator(a)` makes `a` the allocator until the end of the calling
  scope.

## Allocators and Capabilities

* `Allocator :: struct { proc: Allocator_Proc; data: *void; }` and
  `Allocator_Proc :: #type (mode: Allocator_Mode, size: s64, old_size: s64, old_memory: *void, allocator_data: *void) -> *void`,
  with modes:
  * `ALLOCATE`, `RESIZE` (move to a block of `size` bytes, keeping `old_size`
    bytes; `old_memory` may be null), `FREE`
  * Jai's `STARTUP`, `SHUTDOWN`, `THREAD_START`, `THREAD_STOP`, `CREATE_HEAP`,
    `DESTROY_HEAP`, `IS_THIS_YOURS` (whether `old_memory` came from the
    allocator: non-null if so), and `CAPS`
  * `FREE_ALL` and (an ojay extension) `ALLOCATE_ALIGNED` (see
    [Struct layout](language.md#struct-layout-constants-and-distinct-types))

  An allocator returns null for a mode it does not handle; one that switches on
  the mode with `#complete` must list them all. `default_allocator_proc` is the
  runtime's heap. An allocator whose `proc` is null means `context.allocator`.
* **`CAPS`**: Returns the allocator's `Allocator_Caps` (`enum_flags u64`:
  `MULTIPLE_THREADS`, `FREE`, `ACTUALLY_RESIZE`, `IS_THIS_YOURS`, `CREATE_HEAP`,
  `HINT_I_AM_A_FAST_BUMP_ALLOCATOR`, `HINT_I_AM_A_GENERAL_HEAP_ALLOCATOR`,
  `HINT_I_AM_PER_FRAME_TEMPORARY_STORAGE`, `HINT_I_AM_DEBUGGING`) cast to
  `*void`, and stores its name in `(cast(*string) old_memory).*` when
  `old_memory` is not null. `get_capabilities(a) -> Allocator_Caps, string` asks
  for both (`a` with a null proc: `context.allocator`). The default heap answers
  `CAPS` (`"default heap"`: `MULTIPLE_THREADS` — for the `Thread` module's
  threads, not interrupt handlers on bare metal — `FREE`, `ACTUALLY_RESIZE`,
  `CREATE_HEAP`, `HINT_I_AM_A_GENERAL_HEAP_ALLOCATOR`; a separate heap answers
  `"separate heap"` and also `IS_THIS_YOURS`); the temporary allocator answers
  `CAPS` (`"temporary storage"`) and `IS_THIS_YOURS` (whether the pointer is in
  one of its pages).
* **Dynamic arrays**: A dynamic array (`[..]T`) has an `allocator` member, as in
  Jai: it takes `context.allocator` when it first grows and keeps it, so
  `array_add`, `array_free`, and `array_reset` use the allocator its memory came
  from.

## Separate Heaps and Temporary Storage

* **Separate heaps**:
  `default_allocator_proc(.CREATE_HEAP, size, 0, region, null)` returns the
  allocator data of a new heap, used as `Allocator.{default_allocator_proc, heap}`
  (with `alloc`, `New`, `push_allocator`, a dynamic array's allocator, ...), and
  `default_allocator_proc(.DESTROY_HEAP, 0, 0, null, heap)` frees all of it at
  once (its blocks need not be freed one by one).
  * Without a `region`, the heap takes a first chunk of `size` bytes (`0`: 4 KB
    on bare metal, 64 KB on Linux) from the default heap (on hosted Linux from
    `malloc`) and grows by further chunks from there, each at least as big as
    the heap so far.
  * With `region` (a pointer to `size` bytes, e.g. a global array), the heap
    lives in that memory only, its bookkeeping included (about 200 bytes on
    32-bit targets, 600 on x86-64), and does not grow; a region too small for
    that returns null.
  * Each heap is an instance of the runtime's own allocator (see
    [Bare-metal runtime behaviour](embedded.md#bare-metal-runtime-behaviour)):
    `free` / `realloc` of a block that is not this heap's stops the program, as
    does running out of memory (the message gives the heap's state), and
    `IS_THIS_YOURS` tells whether a pointer is an allocated block of the heap.
    A separate heap may be shared by threads (on Linux it takes a lock). In
    `#run` code a separate heap is a set of blocks of the compile-time heap (a
    given region is not used).
  * Nothing in the compiler or runtime sends `STARTUP`..`THREAD_STOP`: a program
    sends them to the allocators that need them. The flag values and the order
    of the modes after `FREE` are ojay's, as Jai does not publish them.
* **Temporary storage**: `temporary_allocator` hands out memory from 4 KB pages
  (bigger requests get a page of their own) taken from the heap when first
  needed; `FREE` does nothing, and `reset_temporary_storage()` frees it all,
  keeping the first page. `tprint` is `sprint` into temporary storage, and
  `talloc(n)` allocates there. `context.temporary_storage` has the usage and its
  high-water mark.

## C Callbacks and `#Context`

`#c_call` and `#foreign` procedures, and procedures marked `#no_context`, have
no context: using `context`, calling a procedure that needs one, or using an
allocating built-in in them is an error, except inside a `push_context` block.

A `#c_call` callback that needs a context either saves one beforehand or creates
a default-initialized one with `#Context`:

```jai
on_log :: (userdata: *void, category: s32, priority: s32, message: *u8) #c_call {
    ctx: #Context;
    push_context ctx {
        log("%", to_string(message));
    }
}
```

`ctx: #Context;` gives a fresh `Context` (default allocator, default logger,
`#add_context` defaults, and its own stack-backed `Temporary_Storage` whose
pages are freed automatically when the scope exits).

## Implementation Details and Differences from Jai

* **Lowering**: The context is one global pointer, `__ojay_context`, which
  points to a static default `Context` (the default allocator is
  `default_allocator_proc`). It needs no initialization at startup, so the C
  `main` that the object defines is unchanged. `push_context` stores the address
  of its copy there and restores the old pointer when the block is left (on the
  same paths as `defer`). Procedures get no hidden parameter: calls cost the
  same, and Jai procedures, `#c_call` procedures, and C functions keep the same
  calling convention. The price is that the context is shared by everything that
  runs, which is fine without threads (with the `Thread` module it is per
  thread: thread-local on Linux, switched with each task on bare metal; under an
  RTOS it is always per task: thread-local on Zephyr, switched by the
  task-switch hooks on FreeRTOS). An interrupt handler runs with the context of
  the code it interrupted; if it pushes one, it restores the pointer before
  returning.
* **The Preload**: `src/preload.jai` (compiled into the compiler) declares all
  of this in Jai. A program gets only the parts it uses. A program that uses
  none of it (no `context`, `push_context`, `Allocator`, `tprint`, ...) calls
  the runtime's heap directly. Otherwise the allocating built-ins go through
  `__allocate`, which calls the runtime directly when the allocator is the
  default one and makes an indirect call otherwise.
* **Differences from Jai**: `push_context` always pushes a copy;
  `ALLOCATE_ALIGNED` is ojay's own mode; `print` (which does not allocate) is
  allowed without a context.

# Standard and Built-In Modules

`#import "Name"` searches in order:
1. A `modules/` directory next to the importing file (`Name.jai` or
   `Name/module.jai`)
2. Any `-I` include directories
3. Built-in / embedded modules compiled into the compiler (documented below)
4. Shipped on-disk module directories (`$OJAY_MODULES_DIR` and
   `<prefix>/lib/ojay/modules`, searched automatically by all `ojay-*` compilers
   and `ojay-lsp`; see [Linux Graphics & Multimedia Modules](graphics.md))

## `Basic` and `Math`

`Basic` and `Math` are built into the compiler, and both also have parts written
in Jai (`src/modules/Basic.jai`, `src/modules/Math.jai`, compiled into the
compiler like the Preload; only what a program uses is checked and compiled, so
the others cost nothing).

### Shared (`Basic` and `Math`)

* `min` and `max` (`(a: $T, b: T) -> T`), and in `Math` `abs` (`(x: $T) -> T`):
  polymorphic `inline` procedures for integers and floats (and distinct types of
  them; `#modify` rejects other types). In `min(3, x)` the constant takes `x`'s
  type (a typed argument for a plain `T` binds `T` when `$T` was given only an
  untyped constant); `min(1, 2.5)` is a `float32`. They are one declaration each
  (`src/scalar.jai`) that both modules offer, so importing both does not make
  the calls ambiguous, and a program's own overloads (`max` of two vectors) sit
  beside them.

### `Basic`

* **Core built-ins**: `print`, `sprint`/`tprint`, `write_string`, `alloc`,
  `free`, `realloc`, `New`, `NewArray`, `array_add`, `array_reserve`,
  `array_free`, `array_reset`, `assert`, `exit`, `memcpy`, `memset`,
  `to_c_string`, `get_command_line_arguments`, integer limits.
* **Polymorphic array procedures**: `array_resize`, `array_copy`, `array_find`,
  `array_add_if_unique`, `array_insert_at`,
  `array_ordered_remove_by_index` / `_by_value`,
  `array_unordered_remove_by_index` / `_by_value`, `array_view`, `peek`,
  `peek_pointer`, `pop`, `swap`.
* **Strings & characters**: `to_string` (of a C string or of data and count),
  `c_style_strlen`, `alloc_string`, `copy_string`, `compare`, `join`
  (`separator`, `before_first`, `after_last`), `is_digit`, `is_alpha`,
  `is_alnum`, `is_space`.
* **`String_Builder`**: A chain of buffers as in Jai: the first,
  `STRING_BUILDER_BUFFER_SIZE` bytes, inside the builder (4096; 512 on bare
  metal), the next ones from the builder's `allocator`, each
  `subsequent_buffer_size` bytes or as large as an append needs;
  `init_string_builder` (with a buffer size), `append` of a string, bytes or a
  byte, `print_to_builder`, `builder_string_length`, `builder_to_string`,
  `write_builder`, `reset` (keeps the buffers for reuse), `free_buffers`,
  `expand`, `ensure_contiguous_space`, `get_base_buffer`, `get_current_buffer`,
  `get_buffer_data`. A builder must not be copied once used.
* **Enums**: `enum_names`, `enum_values_as_s64` (both `T`'s own tables),
  `enum_values_as_enum` (a new array), `enum_range`, `enum_lowest_value`,
  `enum_highest_value`, `enum_range_given_info`.
* **Logging**: `log` / `log_error`, which format like `sprint` and call
  `context.logger` with a `Log_Info` (`location`, the caller's unless `loc` is
  given, `common_flags` from `flags`, and `user_flags`, and `section`: the
  `section` argument, else `context.log_section`, a `*Log_Section` with a
  `name`; `log_error` sets `Log_Flags.ERROR`, which the default logger writes to
  stderr).

### `Math`

* **Scalar functions & constants**: `sqrt`, `sin`, `cos`, `tan`, `atan2`, `pow`,
  `floor`, `ceil`, `round`, `exp`, `log`, `PI`, `TAU`, `PI64`, `TAU64`, `clamp`
  (polymorphic), `lerp`.
* **Vectors**: `Vector2`, `Vector3`, `Vector4` (`x`, `y`, ... and
  `component[i]`), `make_vector2/3/4`, operators `+ - * /` (per component, and
  `*` / `/` by a scalar), unary `-` and `==`, `dot`, `cross`, `length`,
  `length_squared`, `distance`, `normalize` (leaves vectors shorter than
  `epsilon` unchanged), `lerp`.
* **Matrices**: `Matrix2`, `Matrix3`, `Matrix4` (row-major `_11`..`_44`, also
  `coef[row][column]`, `floats`, and a `Matrix4`'s rows as `v[i]`),
  `Matrix2_Identity` / `Matrix3_Identity` / `Matrix4_Identity`, `*` (with
  matrices, vectors, and scalars), `+`, `-`, `==`, `multiply`,
  `transform_point`, `transform_vector`, `transpose`, `determinant`, `inverse`
  (and whether there is one), `make_translation_matrix4`,
  `make_scale_matrix2/3/4`, `make_rotation_matrix2` (an angle in radians),
  `make_matrix3` / `make_matrix4`, `make_look_at_matrix`,
  `make_projection_matrix` (OpenGL clip space),
  `make_orthographic_projection_matrix`.
* **Quaternions**: `Quaternion` (`x`, `y`, `z`, `w`), `Quaternion_Identity`,
  `make_quaternion`, `set_from_axis_and_angle`,
  `make_quaternion_from_axis_and_angle`, `get_axis_and_angle`, `*` (the Hamilton
  product), `+`, `-`, `dot`, `length`, `conjugate`, `inverse`, `normalize`,
  `rotate`, `nlerp`, `slerp`, `get_rotation_matrix`, `rotation_matrix`.

## `Hash_Table`

All Jai (`src/modules/Hash_Table.jai`, `#import "Hash_Table"`):
`Table(Key_Type, Value_Type)` with open addressing, `init`, `deinit`,
`table_add`, `table_set`, `table_find` (value and whether found),
`table_find_pointer`, `table_contains`, `table_remove`, `find_or_add`,
`table_reset`, `table_ensure_space`, `get_hash` overloads, and `fnv1a_hash`.
`for table` gives the values as `it` (`for *` pointers to them) and the keys as
`it_index`, and `remove it` works. Keys can be integers, enums, bools, floats,
pointers, and strings, or anything when the table is given procedures to hash
and compare them: `Table(Point, string, hash_point, points_equal)` (parameters
`given_hash_function` and `given_compare_function`). A table allocates from
`context.allocator` (or the `allocator` set before the first add).

## `String`

All Jai (`src/modules/String.jai`): `equal`, `equal_nocase`, `compare_nocase`,
`starts_with` / `begins_with`, `ends_with`, `find_index_from_left` /
`_from_right` (of a string or a byte), `find_index_of_any_from_left` /
`_from_right`, `contains`, `is_any`, `count`, `slice`, `advance`, `trim` /
`trim_left` / `trim_right`, `split_from_left` / `split_from_right`, `split`
(allocates the array; the pieces are views), `replace`, `to_upper` / `to_lower`
(of a byte), `to_upper_copy`, `to_lower_copy`, `to_upper_in_place`,
`to_lower_in_place`, `string_to_int` (with a base), `string_to_float` (value,
success, remainder), and paths (`path_filename`, `path_strip_filename`,
`path_extension`, `path_strip_extension`).

## `Random`

All Jai (`src/modules/Random.jai`): xorshift128+ with its state in the context
(`#add_context random_state`): `random_seed`, `random_get` (64 bits),
`random_get_zero_to_one`, `_open`, `_float64`, and `random_get_within_range`
(floats, or integers inclusive).

## `File`

All Jai (`src/modules/File.jai`): `File`, `file_open` (`for_writing`,
`keep_existing_content`, `log_errors`), `file_close`, `file_write`, `file_read`,
`file_length`, `file_seek` (`File_Seek_Type`), `file_tell`, `read_entire_file`
(`zero_terminated`), `write_entire_file`, `file_exists`, `file_delete`,
`file_move`, `make_directory_if_it_does_not_exist`.

* **Linux**: Calls the C library.
* **Bare metal**: Files are the debugger's, through semihosting file calls
  (`SYS_OPEN`, `SYS_READ`, `SYS_WRITE`, `SYS_SEEK`, `SYS_FLEN`, `SYS_REMOVE`,
  `SYS_RENAME`) relative to the directory the debugger runs in
  (`tools/run_mcxn947.py --dir`; by default both board runners use a temporary
  directory). Each call stops the core while the debugger does it. Without a
  debugger that handles semihosting every call fails (`file_open` returns
  false), and semihosting cannot make directories
  (`make_directory_if_it_does_not_exist` is false). The module tracks file
  positions for `file_tell` itself (at most 16 files open at once).

## `Thread`

All Jai (`src/modules/Thread.jai`): `Thread` (`proc`, `data`, `index`, `result`,
`stack_size`), `thread_init` (also `stack_size`), `thread_start`,
`thread_is_done` (waiting up to some milliseconds; `-1`: until done),
`thread_deinit`, `thread_yield`, `thread_set_time_slice` (bare metal); `Mutex`
(`init`, `lock`, `unlock`, `destroy`), `Semaphore` (`init`, `signal`, `wait_for`
with a timeout, `destroy`); `atomic_add` (integers), `atomic_swap`, and
`compare_and_swap` (integers and pointers), polymorphic over values of 1, 2, 4,
and 8 bytes: integers, enums, and distinct types of them (`#modify` rejects
other types). The runtime does them with the target's atomic instructions (x86
`lock`, Arm `LDREX`/`STREX`, RISC-V `LR`/`SC` and AMOs).

A program that imports `Thread` has a current context per thread: each thread
runs in a copy of the context `thread_init` was called in, with its own
temporary storage and `context.thread_index` (the main thread's is 0).

* **Linux**: POSIX threads; the current context is a thread-local variable.
* **Bare metal**: Threads on the one core, cooperative unless the program turns
  on time slicing. A thread runs until it yields: `thread_yield`, or a wait in
  `thread_is_done`, `lock`, or `wait_for` (which yield until the thing happens).
  The threads take turns in the order they were started, after the main thread.
  With `thread_set_time_slice(ms)` (an ojay addition; on Linux it does nothing)
  a thread that runs `ms` milliseconds without yielding is switched out for the
  next one, at any instruction (`thread_set_time_slice(0)` turns it off again);
  the heap, `print` / `write_string`, and the module's own data are guarded
  against that, and the program's shared data needs atomics, a `Mutex`, or a
  `Semaphore`, as with threads on an operating system. Each thread has its own
  stack (`stack_size` bytes, default 4096, allocated by `thread_start` with the
  allocator `thread_init` was called with). Its lowest 256 bytes are a guard: on
  the Cortex-M33 the stack limit register stops the thread before it reaches
  them (a fault, exit status 134), and a thread that wrote into them anyway
  (RISC-V) stops the program at its next yield or when it ends. Every switch is
  an exception (PendSV on Cortex-M; `ecall` or the timer's interrupt on RISC-V),
  which saves all of the thread's registers (FPU ones too) and the current
  context pointer on its stack, so a `push_context` stays in effect across
  switches; a thread's stack also holds the frames of the interrupts taken while
  it runs. The waits' timeouts are milliseconds of the runtime's clock: SysTick
  at 1 kHz on Cortex-M (counting the core clock, which the board script gives as
  `__ojay_core_clock_hz`: 48 MHz on the MCX N947, 20 MHz on the MPS2 AN505; 48
  MHz when a script does not say), SYSTIMER on the ESP32-C6, and the CLINT's
  `mtime` on the generic RISC-V runtimes (QEMU `virt`); the slices are
  SysTick's, the ESP32-C6's SYSTIMER alarm 0 (CPU interrupt 9), and `mtimecmp`.
  A wait without a timeout whose thread cannot be woken (every other thread
  waits without a timeout too, and a whole round changed nothing) is a deadlock,
  which stops the program. 64-bit atomics mask interrupts (these cores have no
  64-bit exclusive access; the narrower ones are lock-free); `signal` may be
  called from an interrupt handler.
* **RTOS (`OS == .FREERTOS` or `.ZEPHYR`)**: RTOS tasks, mutexes, and
  semaphores, preemptive (see [Running under an RTOS](rtos.md)).

## `Console` (ojay extension)

All Jai (`src/modules/Console.jai`, `#import "Console"`): reads the program's
console input: `console_read(buffer, count)` (waits for input, then returns what
there is: the count, `0` at the end of the input, `-1` without console input)
and `console_read_line()` (a line without its `\n`, allocated with
`context.allocator`, and `false` at the end of the input). On Linux that is
standard input; on the boards the debugger's console through semihosting
(OpenOCD's standard input), otherwise the board's console (see
[Bare-metal runtime behaviour](embedded.md#bare-metal-runtime-behaviour)).
Reading waits; on bare metal no thread runs meanwhile.

## `Hardware` (ojay embedded extension)

`#import "Hardware"` provides `volatile_load(p)` and `volatile_store(p, value)`
for memory-mapped registers (integers, floats, enums, bools, and pointers). Jai
has no `volatile`, and without it the optimizer may merge or drop register
accesses. `examples/blink.jai` uses them to blink the FRDM-MCXN947's LED. A
pointer to a fixed address is a compile-time constant
(`GPIO0 :: cast(*GPIO_Type) 0x4009_6000;`), so register blocks can be described
as structs, as in CMSIS headers (see
[Register definitions](embedded.md#register-definitions-from-svd-files-and-cmsis-headers)).

## `Compiler` and `Program_Print`

Compile-time only:
* `Compiler` (`src/modules/Compiler.jai`): `Code_Node` and its node types,
  `compiler_get_nodes`, `compiler_get_code`, `get_children`, the message loop
  (`get_current_workspace`, `compiler_begin_intercept`,
  `compiler_wait_for_message`, `compiler_end_intercept`, `add_build_string`,
  `Message`, `Message_Import`, `Message_File`, `Message_Typechecked`,
  `Message_Phase`, `Message_Complete`), and workspaces
  (`compiler_create_workspace`, `add_build_file`, `Build_Options`,
  `get_build_options`, `set_build_options`).
* `Program_Print` (`src/modules/Program_Print.jai`): `print_expression`,
  `expression_to_string`, `operator_to_string`.

See [Metaprogramming](metaprogramming.md) for full details.

## `POSIX`

All Jai (`src/modules/POSIX.jai`; Linux on x86-64 and AArch64, which it
`#assert`s; where their glibc differs — `struct stat`, `nlink_t`, `blksize_t`,
`O_DIRECTORY`, and `O_NOFOLLOW` — each target has its own): the common C library
and POSIX calls as `#foreign` declarations:

* **Files**: `open`, `openat`, `creat`, `read`, `write`, `pread`, `pwrite`,
  `readv`, `writev`, `lseek`, `close`, `fsync`, `ftruncate`, `dup`, `dup2`,
  `pipe`, `fcntl`, `isatty`, `stat`, `fstat`, `lstat`, `access`, `chmod`,
  `umask`, `unlink`, `rename`, `link`, `symlink`, `readlink`, `mkdir`, `rmdir`,
  `chdir`, `getcwd`, `opendir` / `readdir` / `closedir`, `poll`.
* **Processes**: `getpid`, `getppid`, `getuid`, ..., `fork`, `execv`, `execvp`,
  `waitpid`, `_exit`, `kill`, `raise`, `signal`, `getenv`, `setenv`, `unsetenv`,
  `sysconf`, `uname`, `gethostname`, `sched_yield`.
* **Time**: `time`, `clock_gettime`, `clock_getres`, `gettimeofday`,
  `nanosleep`, `sleep`, `usleep`, `localtime_r`, `gmtime_r`, `mktime`, `timegm`,
  `strftime`.
* **Dynamic loading**: `dlopen`, `dlsym`, `dlclose`, `dlerror`, `RTLD_*` (also
  wrapped by [`Dynamic_Library`](graphics.md#dynamic_library)).
* **Errors**: `errno()`, `set_errno`, `strerror`.

The types have glibc's layouts (`stat_t` is `struct stat`; `timespec`,
`timeval`, `tm`, `utsname`, `dirent`, `pollfd`, `iovec`, `DIR`), with the C type
names (`off_t`, `pid_t`, `mode_t`, ...) and constants (`O_*`, `SEEK_*`, `S_IF*`,
`E*`, `SIG*`, `CLOCK_*`, `POLL*`, `DT_*`, `_SC_*`, ...); the macros are
procedures (`S_ISDIR(mode)`, `WEXITSTATUS(status)`, ...). `tools/check_c_abi.py`
checks all of it against the C headers. The static x86-64 runtime has no C
library, so programs that use the module link with the hosted one.

## Command-Line Arguments and Differences from Jai

* **Differences from Jai's modules**: `array_reserve` and `String_Builder`
  memory come from the array's / builder's allocator (`context.allocator` when
  it first grows), and a `Log_Section` only has a `name`. `print` shows
  anonymous struct and union members inline, so a `Vector3` prints as
  `{1, 2, 3}`. The allocating procedures use `context.allocator`; `alloc`,
  `free`, `realloc`, `New`, and `NewArray` also take an explicit allocator
  (`alloc(n, a)`, `New(T, allocator = a)`), and `New` / `NewArray` take
  `initialized = false`.
* **Command-line arguments**: `get_command_line_arguments()` returns the
  program's arguments as a `[] string`, the program name first; the array and
  strings belong to the runtime (do not free them). Bare-metal programs get
  theirs from the debugger or simulator through semihosting (`SYS_GET_CMDLINE`:
  the line is split at spaces, `"double quotes"` group words;
  `tools/run_mcxn947.py --arg=x`, `tools/run_esp32c6.py --arg=x`, QEMU's
  `-semihosting-config ...,arg=x`), and an empty array without semihosting;
  `#run` code gets an empty array. Jai's `__command_line_arguments: [] *u8` (in
  the Preload, visible without imports) has the same arguments as C strings; the
  `main` the compiler makes fills it in from `argc` / `argv`, so it is empty
  under `#run` and in an object without `main`.

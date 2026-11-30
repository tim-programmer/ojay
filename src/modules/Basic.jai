// The part of module Basic that is written in Jai. The rest (print, sprint,
// alloc, New, array_add, array_reserve, ...) is built into the compiler.
// Like the Preload, these declarations are only checked and compiled when a
// program uses them.

// ------------------------------------------------------------------ arrays

// Makes `array` hold `new_count` items. New items get T's default value
// unless `initialize` is false; a shorter count keeps the memory.
array_resize :: (array: *[..] $T, new_count: s64, initialize := true) {
    if new_count > array.allocated  array_reserve(array, new_count);
    if initialize && new_count > array.count {
        blank: T;
        for i: array.count..new_count-1  array.data[i] = blank;
    }
    array.count = new_count;
}

// Replaces the items of `dest` with copies of those of `source`.
array_copy :: (dest: *[..] $T, source: [] T) {
    if source.count > dest.allocated  array_reserve(dest, source.count);
    if source.count  memcpy(dest.data, source.data, source.count * size_of(T));
    dest.count = source.count;
}

// A new array (allocated with context.allocator) holding copies of `array`'s items.
array_copy :: (array: [] $T) -> [] T {
    result := NewArray(array.count, T, initialized = false);
    if array.count  memcpy(result.data, array.data, array.count * size_of(T));
    return result;
}

// Whether `item` is in `array`, and the index of its first occurrence (-1 if none).
array_find :: (array: [] $T, item: T) -> bool, s64 {
    for array  if it == item  return true, it_index;
    return false, -1;
}

// Adds `item` unless it is in `array` already. Returns whether it was added,
// and its index.
array_add_if_unique :: (array: *[..] $T, item: T) -> bool, s64 {
    found, index := array_find(array.*, item);
    if found  return false, index;
    array_add(array, item);
    return true, array.count - 1;
}

// Inserts `item` at `index` (0..count), moving the items from there up by one.
array_insert_at :: (array: *[..] $T, item: T, index: s64) {
    assert(index >= 0 && index <= array.count, "array_insert_at: index out of range");
    array_add(array);
    i := array.count - 1;
    while i > index {
        array.data[i] = array.data[i - 1];
        i -= 1;
    }
    array.data[index] = item;
}

// Removes the item at `index`, keeping the order of the others.
array_ordered_remove_by_index :: (array: *[..] $T, index: s64) {
    assert(index >= 0 && index < array.count, "array_ordered_remove_by_index: index out of range");
    for i: index..array.count-2  array.data[i] = array.data[i + 1];
    array.count -= 1;
}

// Removes the item at `index` by moving the last item there.
array_unordered_remove_by_index :: (array: *[..] $T, index: s64) {
    assert(index >= 0 && index < array.count, "array_unordered_remove_by_index: index out of range");
    last := array.count - 1;
    if index != last  array.data[index] = array.data[last];
    array.count -= 1;
}

// Removes every occurrence of `item`, keeping the order of the others.
// Returns how many were removed.
array_ordered_remove_by_value :: (array: *[..] $T, item: T) -> s64 {
    kept := 0;
    for i: 0..array.count-1 {
        if array.data[i] == item  continue;
        if kept != i  array.data[kept] = array.data[i];
        kept += 1;
    }
    removed := array.count - kept;
    array.count = kept;
    return removed;
}

// Removes occurrences of `item` (only the first one with stop_after_first),
// moving the last item into each hole. Returns how many were removed.
array_unordered_remove_by_value :: (array: *[..] $T, item: T, stop_after_first := false) -> s64 {
    removed := 0;
    i := 0;
    while i < array.count {
        if array.data[i] == item {
            array.data[i] = array.data[array.count - 1];
            array.count -= 1;
            removed += 1;
            if stop_after_first  break;
        } else {
            i += 1;
        }
    }
    return removed;
}

// `count` items of `array` from `index` on, without copying them.
array_view :: (array: [] $T, index: s64, count: s64) -> [] T {
    assert(index >= 0 && count >= 0 && index + count <= array.count, "array_view: range out of bounds");
    result: [] T;
    result.data = array.data + index;
    result.count = count;
    return result;
}

// The last item.
peek :: (array: [] $T) -> T {
    assert(array.count > 0, "peek: the array is empty");
    return array.data[array.count - 1];
}

// A pointer to the last item, or null if there is none.
peek_pointer :: (array: [] $T) -> *T {
    if array.count == 0  return null;
    return *array.data[array.count - 1];
}

// Removes the last item and returns it.
pop :: (array: *[..] $T) -> T {
    assert(array.count > 0, "pop: the array is empty");
    array.count -= 1;
    return array.data[array.count];
}

swap :: (a: *$T, b: *T) {
    t := a.*;
    a.* = b.*;
    b.* = t;
}

// ------------------------------------------------------------------ strings

// The length of a zero-terminated C string.
c_style_strlen :: (s: *u8) -> s64 {
    if !s  return 0;
    n := 0;
    while s[n]  n += 1;
    return n;
}

// A zero-terminated C string as a string (not copied).
to_string :: (s: *u8) -> string {
    result: string;
    result.data = s;
    result.count = c_style_strlen(s);
    return result;
}

// `count` bytes of memory as a string (not copied).
to_string :: (data: *u8, count: s64) -> string {
    result: string;
    result.data = data;
    result.count = count;
    return result;
}

// A new string of `count` bytes (allocated with context.allocator, not initialized).
alloc_string :: (count: s64) -> string {
    result: string;
    result.data = alloc(count);
    result.count = count;
    return result;
}

// A copy of `s` (allocated with context.allocator).
copy_string :: (s: string) -> string {
    if !s.count  return "";
    result := alloc_string(s.count);
    memcpy(result.data, s.data, s.count);
    return result;
}

// Compares bytewise: negative if a < b, 0 if equal, positive if a > b.
compare :: (a: string, b: string) -> s64 {
    n := ifx a.count < b.count then a.count else b.count;
    for i: 0..n-1 {
        if a[i] != b[i]  return cast(s64) a[i] - cast(s64) b[i];
    }
    return a.count - b.count;
}

is_digit :: (c: u8) -> bool { return c >= #char "0" && c <= #char "9"; }
is_alpha :: (c: u8) -> bool { return (c >= #char "a" && c <= #char "z") || (c >= #char "A" && c <= #char "Z"); }
is_alnum :: (c: u8) -> bool { return is_alpha(c) || is_digit(c) || c == #char "_"; }
is_space :: (c: u8) -> bool {
    return c == #char " " || c == #char "\t" || c == #char "\n" || c == #char "\r" || c == 11 || c == 12;
}

// ------------------------------------------------------------------ String_Builder

// Text assembled piece by piece, as in Jai: a chain of buffers. The first one
// is inside the builder (`initial_bytes`), so short texts allocate nothing;
// more come from the builder's allocator (context.allocator when it first
// needs one), each `subsequent_buffer_size` bytes or as large as an append
// needs. A builder works without init_string_builder (it starts empty), and
// must not be copied once used (its first buffer points into it).
#if OS == .NONE || OS == .FREERTOS || OS == .ZEPHYR  STRING_BUILDER_BUFFER_SIZE :: 512;  // (small stacks)
else             STRING_BUILDER_BUFFER_SIZE :: 4096;

String_Builder :: struct {
    Buffer :: struct {
        count: s64;       // bytes used
        allocated: s64;   // bytes of data after this header
        ocupied: s64;     // (as in Jai: the bytes of the whole buffer)
        next: *Buffer;
    }

    allocator: Allocator;
    subsequent_buffer_size: s64 = STRING_BUILDER_BUFFER_SIZE;
    current_buffer: *Buffer;
    failed: bool;  // an allocation failed (text was lost)
    initial_bytes: [STRING_BUILDER_BUFFER_SIZE] u8 #align 8;
}

// Starts (or restarts) the builder empty; buffer_size > 0 sets the size of the
// buffers it allocates later.
init_string_builder :: (builder: *String_Builder, buffer_size: s64 = -1) {
    if buffer_size > 0  builder.subsequent_buffer_size = buffer_size;
    if builder.subsequent_buffer_size <= 0  builder.subsequent_buffer_size = STRING_BUILDER_BUFFER_SIZE;
    base := get_base_buffer(builder);
    base.count = 0;
    base.allocated = size_of(type_of(builder.initial_bytes)) - size_of(String_Builder.Buffer);
    base.ocupied = size_of(type_of(builder.initial_bytes));
    base.next = null;
    builder.current_buffer = base;
    builder.failed = false;
}

get_base_buffer :: (builder: *String_Builder) -> *String_Builder.Buffer {
    return cast(*String_Builder.Buffer) builder.initial_bytes.data;
}

get_current_buffer :: (builder: *String_Builder) -> *String_Builder.Buffer {
    if !builder.current_buffer  init_string_builder(builder);
    return builder.current_buffer;
}

// The bytes a buffer holds (right after its header).
get_buffer_data :: (buffer: *String_Builder.Buffer) -> *u8 {
    return cast(*u8) (buffer + 1);
}

// Moves on to the next buffer (reusing one kept by reset, else allocating
// one with room for at least `min_bytes`). Returns whether it worked.
expand :: (builder: *String_Builder, min_bytes: s64 = 0) -> bool {
    current := get_current_buffer(builder);
    if current.next && current.next.allocated >= min_bytes {
        builder.current_buffer = current.next;
        builder.current_buffer.count = 0;
        return true;
    }
    if !builder.allocator.proc  builder.allocator = context.allocator;
    size := builder.subsequent_buffer_size;
    if size < min_bytes  size = min_bytes;
    buffer := cast(*String_Builder.Buffer) alloc(size_of(String_Builder.Buffer) + size, builder.allocator);
    if !buffer {
        builder.failed = true;
        return false;
    }
    buffer.count = 0;
    buffer.allocated = size;
    buffer.ocupied = size_of(String_Builder.Buffer) + size;
    buffer.next = current.next;  // (a smaller kept buffer stays in the chain, after it)
    current.next = buffer;
    builder.current_buffer = buffer;
    return true;
}

// Makes sure the current buffer has `bytes` free bytes in a row.
ensure_contiguous_space :: (builder: *String_Builder, bytes: s64) -> bool {
    current := get_current_buffer(builder);
    if current.allocated - current.count >= bytes  return true;
    return expand(builder, bytes);
}

append :: (builder: *String_Builder, data: *u8, count: s64) {
    current := get_current_buffer(builder);
    done: s64 = 0;
    while done < count {
        free_bytes := current.allocated - current.count;
        if free_bytes == 0 {
            if !expand(builder, count - done)  return;
            current = builder.current_buffer;
            continue;
        }
        n := count - done;
        if n > free_bytes  n = free_bytes;
        memcpy(get_buffer_data(current) + current.count, data + done, n);
        current.count += n;
        done += n;
    }
}

append :: (builder: *String_Builder, s: string) {
    append(builder, s.data, s.count);
}

append :: (builder: *String_Builder, byte: u8) {
    current := get_current_buffer(builder);
    if current.count == current.allocated {
        if !expand(builder)  return;
        current = builder.current_buffer;
    }
    get_buffer_data(current)[current.count] = byte;
    current.count += 1;
}

// Appends formatted text, as sprint formats it.
print_to_builder :: (builder: *String_Builder, format: string, args: .. Any) {
    s := sprint(format, ..args);
    append(builder, s);
    free(s);
}

builder_string_length :: (builder: *String_Builder) -> s64 {
    if !builder.current_buffer  return 0;
    n: s64 = 0;
    buffer := get_base_buffer(builder);
    while buffer {
        n += buffer.count;
        if buffer == builder.current_buffer  break;
        buffer = buffer.next;
    }
    return n;
}

// The text so far, as a new string (allocated with `allocator`, else
// context.allocator), after `extra_bytes_to_prepend` bytes left for the
// caller. The builder is emptied (its memory is kept for reuse).
builder_to_string :: (builder: *String_Builder, allocator: Allocator = .{}, extra_bytes_to_prepend := 0) -> string {
    a := ifx allocator.proc then allocator else context.allocator;
    n := builder_string_length(builder);
    result: string;
    result.count = extra_bytes_to_prepend + n;
    if result.count  result.data = alloc(result.count, a);
    if n {
        at := result.data + extra_bytes_to_prepend;
        buffer := get_base_buffer(builder);
        while buffer {
            if buffer.count  memcpy(at, get_buffer_data(buffer), buffer.count);
            at += buffer.count;
            if buffer == builder.current_buffer  break;
            buffer = buffer.next;
        }
    }
    reset(builder);
    return result;
}

// Writes the text to stdout (or stderr) and empties the builder unless told
// not to. Returns how many bytes it wrote.
write_builder :: (builder: *String_Builder, do_reset := true, to_standard_error := false) -> s64 {
    if !builder.current_buffer  return 0;
    n: s64 = 0;
    buffer := get_base_buffer(builder);
    while buffer {
        if buffer.count {
            s: string;
            s.data = get_buffer_data(buffer);
            s.count = buffer.count;
            write_string(s, to_standard_error);
            n += buffer.count;
        }
        if buffer == builder.current_buffer  break;
        buffer = buffer.next;
    }
    if do_reset  reset(builder);
    return n;
}

// The strings one after another with `separator` between them (and before the
// first / after the last one if asked), in memory from context.allocator.
join :: (inputs: .. string, separator := "", before_first := false, after_last := false) -> string {
    if !inputs.count  return "";
    seps := inputs.count - 1;
    if before_first  seps += 1;
    if after_last  seps += 1;
    count := seps * separator.count;
    for inputs  count += it.count;
    if !count  return "";
    result := alloc_string(count);
    at := result.data;
    put :: (at: *u8, s: string) -> *u8 {
        if s.count  memcpy(at, s.data, s.count);
        return at + s.count;
    }
    if before_first  at = put(at, separator);
    for inputs {
        if it_index  at = put(at, separator);
        at = put(at, it);
    }
    if after_last  at = put(at, separator);
    return result;
}

// Empties the builder, keeping its memory (the buffers it allocated are
// reused as it fills again).
reset :: (builder: *String_Builder) {
    if !builder.current_buffer  return;
    buffer := get_base_buffer(builder);
    while buffer {
        buffer.count = 0;
        buffer = buffer.next;
    }
    builder.current_buffer = get_base_buffer(builder);
}

// Empties the builder and frees the buffers it allocated.
free_buffers :: (builder: *String_Builder) {
    if !builder.current_buffer  return;
    buffer := get_base_buffer(builder).next;
    while buffer {
        next := buffer.next;
        free(buffer, builder.allocator);
        buffer = next;
    }
    get_base_buffer(builder).next = null;
    get_base_buffer(builder).count = 0;
    builder.current_buffer = get_base_buffer(builder);
}

// ------------------------------------------------------------------ logging

// Formats a message (as sprint does) and hands it to context.logger, with
// the caller's location and the flags in the Log_Info.
log :: (format: string, args: .. Any, loc := #caller_location, flags := Log_Flags.NONE, user_flags: u32 = 0,
        section: *Log_Section = null) {
    __log(format, args, loc, flags, user_flags, section);
}

// log with Log_Flags.ERROR: the default logger writes it to stderr.
log_error :: (format: string, args: .. Any, loc := #caller_location, user_flags: u32 = 0, section: *Log_Section = null) {
    __log(format, args, loc, .ERROR, user_flags, section);
}

__log :: (format: string, args: [] Any, loc: Source_Code_Location, flags: Log_Flags, user_flags: u32,
          section: *Log_Section) {
    message := sprint(format, ..args);
    info: Log_Info;
    info.source_identifier = context.log_source_identifier;
    info.location = loc;
    info.common_flags = flags;
    info.user_flags = user_flags;
    info.section = ifx section then section else context.log_section;
    if context.logger  context.logger(message, context.logger_data, info);
    free(message);
}

// ------------------------------------------------------------------ enums
//
// The members of enum type T, from its type information. enum_names and
// enum_values_as_s64 return T's own tables (do not free or change them);
// enum_values_as_enum returns a new array (context.allocator).

enum_names :: ($T: Type) -> [] string {
    info: *Type_Info_Enum = type_info(T);
    return info.names;
}

enum_values_as_s64 :: ($T: Type) -> [] s64 {
    info: *Type_Info_Enum = type_info(T);
    return info.values;
}

enum_values_as_enum :: ($T: Type) -> [] T {
    info: *Type_Info_Enum = type_info(T);
    result := NewArray(info.values.count, T, initialized = false);
    for info.values  result[it_index] = cast,no_check(T) it;
    return result;
}

// The lowest and highest member values of the enum `info` describes, compared
// as its base type (signed or unsigned); 0, 0 for an enum without members.
enum_range_given_info :: (info: *Type_Info_Enum) -> (lowest: s64, highest: s64) {
    if info.values.count == 0  return 0, 0;
    lowest := info.values[0];
    highest := lowest;
    signed := info.internal_type.signed;
    for info.values {
        if signed {
            if it < lowest   lowest = it;
            if it > highest  highest = it;
        } else {
            if cast,no_check(u64) it < cast,no_check(u64) lowest   lowest = it;
            if cast,no_check(u64) it > cast,no_check(u64) highest  highest = it;
        }
    }
    return lowest, highest;
}

enum_range :: ($T: Type) -> (lowest: T, highest: T) {
    lowest, highest := enum_range_given_info(type_info(T));
    return cast,no_check(T) lowest, cast,no_check(T) highest;
}

enum_highest_value :: ($T: Type) -> T {
    _, highest := enum_range(T);
    return highest;
}

enum_lowest_value :: ($T: Type) -> T {
    lowest := enum_range(T);
    return lowest;
}

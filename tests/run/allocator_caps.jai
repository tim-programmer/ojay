// The other Allocator_Modes: CAPS (with get_capabilities) and IS_THIS_YOURS,
// answered by the default heap and the temporary allocator and by an
// allocator of the program's own; a mode it does not handle gets null.
#import "Basic";

Counter :: struct { allocations: int; }

counting :: (mode: Allocator_Mode, size: s64, old_size: s64, old_memory: *void, data: *void) -> *void {
    c := cast(*Counter) data;
    if mode == {
        case .CAPS;
            if old_memory { (cast(*string) old_memory).* = "counting"; }
            return cast(*void) cast(u64) (Allocator_Caps.FREE | .ACTUALLY_RESIZE);
        case .STARTUP; #through;
        case .SHUTDOWN;
            return null;
        case .ALLOCATE;
            c.allocations += 1;
    }
    return default_allocator_proc(mode, size, old_size, old_memory, null);
}

main :: () {
    caps, name := get_capabilities(context.allocator);
    print("%: %\n", name, caps);
    caps, name = get_capabilities(temporary_allocator);
    print("%: %\n", name, caps);
    c: Counter;
    counter := Allocator.{counting, *c};
    counter.proc(.STARTUP, 0, 0, null, counter.data);
    caps, name = get_capabilities(counter);
    print("%: %, frees: %\n", name, caps, (caps & .FREE) != 0);
    push_allocator(counter);
    p := alloc(16);
    caps, name = get_capabilities(.{});  // a null proc: context.allocator
    print("context: % (% allocation)\n", name, c.allocations);

    t := talloc(32);
    yours :: (a: Allocator, memory: *void) -> bool { return a.proc(.IS_THIS_YOURS, 0, 0, memory, a.data) != null; }
    print("temporary: % %\n", yours(temporary_allocator, t), yours(temporary_allocator, p));
    heap := default_allocator_proc(.CREATE_HEAP, 0, 0, null, null);
    print("heap creates heaps: %\n", heap != null);
    caps, name = get_capabilities(.{default_allocator_proc, heap});
    print("%: %\n", name, caps);
    default_allocator_proc(.DESTROY_HEAP, 0, 0, null, heap);
    print("% %\n", cast(int) Allocator_Mode.IS_THIS_YOURS, cast(int) Allocator_Mode.CAPS);
    free(p);
    counter.proc(.SHUTDOWN, 0, 0, null, counter.data);
}

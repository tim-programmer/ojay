// Allocator_Mode.CREATE_HEAP / DESTROY_HEAP on the default heap: separate
// heaps carved from the default heap (growing in chunks) or made in a given
// region, used as Allocator.{default_allocator_proc, heap}, also at compile time.
#import "Basic";

Node :: struct { value: int; next: *Node; }
Wide :: struct { tag: u8; v: [4] float32 #align 64; }

create_heap :: (size: s64 = 0, region: *void = null) -> Allocator {
    return .{default_allocator_proc, default_allocator_proc(.CREATE_HEAP, size, 0, region, null)};
}
destroy_heap :: (a: Allocator) { a.proc(.DESTROY_HEAP, 0, 0, null, a.data); }
yours :: (a: Allocator, p: *void) -> bool { return a.proc(.IS_THIS_YOURS, 0, 0, p, a.data) != null; }

// A list of n nodes built in a heap of its own, summed, then the whole heap freed.
sum_in_own_heap :: (n: int) -> int {
    heap := create_heap(256);   // small chunks: the heap has to grow
    defer destroy_heap(heap);
    list: *Node;
    push_allocator(heap);
    for 1..n {
        node := New(Node);
        node.value = it;
        node.next = list;
        list = node;
    }
    total := 0;
    while list { total += list.value; list = list.next; }
    return total;
}

COMPILE_TIME_SUM :: #run sum_in_own_heap(50);

main :: () {
    a := create_heap();
    b := create_heap(1024);
    print("made: % %\n", a.data != null, b.data != null);

    p := alloc(100, a);
    q := alloc(100, b);
    print("p in a: %, p in b: %, q in b: %\n", yours(a, p), yours(b, p), yours(b, q));
    memset(p, 7, 100);
    p = realloc(p, 5000, 100, a);   // more than a's first chunk on bare metal: a grows
    bytes := cast(*u8) p;
    print("kept: % %, still a's: %\n", bytes[0], bytes[99], yours(a, p));
    free(p, a);
    print("freed: %\n", yours(a, p));

    {
        push_allocator(b);
        s := sprint("% + % = %", 1, 2, 3);
        numbers: [..] int;
        for 1..20  array_add(*numbers, it * it);
        w := New(Wide);
        print("% / % / aligned: %\n", s, numbers[19], (cast(u64) *w.v) % 64 == 0);
        print("in b: % % %\n", yours(b, s.data), yours(b, numbers.data), yours(b, w));
    }

    print("sum: % %\n", sum_in_own_heap(100), COMPILE_TIME_SUM);

    // A heap in a region of the program's own: everything stays inside it.
    region: [2048] u8;
    r := create_heap(region.count, region.data);
    inside :: (p: *void, region: [] u8) -> bool {
        return cast(*u8) p >= region.data && cast(*u8) p < region.data + region.count;
    }
    x := alloc(64, r);
    y := alloc(200, r);
    print("region: % %, yours: %\n", inside(x, region), inside(y, region), yours(r, y));
    free(x, r);
    z := alloc(32, r);
    print("reused: %\n", z == x);
    print("too small: %\n", default_allocator_proc(.CREATE_HEAP, 16, 0, region.data, null) == null);

    destroy_heap(r);
    destroy_heap(b);
    destroy_heap(a);
    print("done\n");
}

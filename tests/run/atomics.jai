// The Thread module's atomics on every integer size, enums, distinct types
// and pointers.
#import "Basic";
#import "Thread";

Mode :: enum u16 { IDLE; RUNNING; DONE :: 300; }
Ticket :: #type,distinct u32;
Node :: struct { value: int; }

main :: () {
    a8: u8 = 250;
    print("% ", atomic_add(*a8, 10));     // wraps around
    print("%\n", a8);
    s8v: s8 = -3;
    print("% ", atomic_add(*s8v, -125));
    print("%\n", s8v);
    a16: s16 = 1000;
    print("% %\n", atomic_add(*a16, -2000), a16);
    a32: u32 = 0xFFFF_FFF0;
    print("% %\n", atomic_add(*a32, 0x20), a32);
    a64: s64 = 1 << 40;
    print("% %\n", atomic_add(*a64, 1), a64);
    i: int = 7;
    print("% %\n", atomic_swap(*i, 9), i);

    print("% % ", atomic_swap(*a8, 1), a8);
    print("% % ", atomic_swap(*a16, 30000), a16);
    print("% %\n", atomic_swap(*a32, 5), a32);

    print("% ", compare_and_swap(*a8, 2, 3));      // not 2: unchanged
    print("% % ", compare_and_swap(*a8, 1, 3), a8);
    print("% % ", compare_and_swap(*a16, 30000, -1), a16);
    print("% % ", compare_and_swap(*a32, 4, 6), a32);
    print("% %\n", compare_and_swap(*a64, (1 << 40) + 1, -5), a64);

    m := Mode.IDLE;
    print("% % ", atomic_swap(*m, .RUNNING), m);
    print("% % ", compare_and_swap(*m, .RUNNING, .DONE), m);
    print("% %\n", atomic_add(*m, cast(Mode) 1), cast(u16) m);

    t: Ticket = 41;
    print("% %\n", atomic_add(*t, 1), cast(u32) t);

    first := New(Node);  first.value = 1;
    second := New(Node); second.value = 2;
    head: *Node = first;
    print("% ", atomic_swap(*head, second).value);
    print("% ", compare_and_swap(*head, first, first));   // head is second
    print("% %\n", compare_and_swap(*head, second, first), head.value);
}

// A Jai procedure as an interrupt handler, on the FRDM-MCXN947.
//
// The multi-rate timer (MRT) interrupts 1000 times a second. Its handler,
// a #c_call procedure installed in a vector table in RAM, counts the ticks
// and toggles the blue LED every 250 of them. Meanwhile main sleeps in
// `wfi` and reports, once a second, how far the handler's count has got;
// at the end it compares it with the runtime's own clock (SysTick).
//
// Shows: #c_call procedures as handlers, a #align'ed global vector table,
// #asm (cpsie/cpsid, dsb/isb, wfi), volatile register access.

#load "frdm_mcxn947.jai";

TICK_HZ :: 1000;
SECONDS :: 5;

ticks: u32;   // written by the handler only

mrt_handler :: () #c_call {
    mrt_acknowledge(0);
    t := volatile_load(*ticks) + 1;
    volatile_store(*ticks, t);
    if t % (TICK_HZ / 4) == 0  led_toggle(.BLUE);
}

main :: () {
    init_leds();
    enable(PERIPH_MRT);
    set_interrupt_handler(IRQ_MRT0, mrt_handler);
    nvic_enable(IRQ_MRT0);

    start := clock_ms();
    mrt_start(0, TICK_HZ);
    print("MRT channel 0 at % Hz, handler at %\n", TICK_HZ, cast(*void) mrt_handler);

    for 1..SECONDS {
        while clock_ms() - start < cast(u64) it * 1000  wait_for_interrupt();
        print("% s: % ticks\n", it, volatile_load(*ticks));
    }

    mrt_stop(0);
    leds_off();
    elapsed := clock_ms() - start;
    total := volatile_load(*ticks);
    print("% ticks in % ms\n", total, elapsed);
    // The MRT and SysTick (the core clock) don't count quite the same clock:
    // on the board they were found to differ by 0.1% to 1%.
    // Way off would mean a wrong clock or a handler run twice per interrupt.
    permille := (cast(s64) total - cast(s64) elapsed) * 1000 / cast(s64) elapsed;
    print("the MRT's clock against the core clock: % per mille\n", permille);
    if permille < -20 || permille > 20 {
        print("that is too far off\n");
        exit(1);
    }
}

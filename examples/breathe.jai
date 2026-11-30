// The RGB LED of the FRDM-MCXN947 "breathes" through the colours, dimmed by
// software PWM from a timer interrupt.
//
// The brightness curve is computed while compiling: #run evaluates
// make_breath_table() (a raised cosine, gamma-corrected for the eye) and the
// result is a constant table in flash, so the chip never computes a cosine
// or a power. The MRT interrupts PWM_HZ * LEVELS times a second; its handler
// switches each LED on for the first `duty` of every LEVELS ticks. main
// moves the three duties along the table, a third of a breath apart, and
// sleeps in `wfi` in between.
//
// Shows: #run computing data at compile time (with Math's cos and pow on the
// host), constant tables indexed at run time, a #c_call interrupt handler.

#load "frdm_mcxn947.jai";
#import "Math";

PWM_HZ :: 200;                  // full PWM periods a second (no visible flicker)
LEVELS :: 64;                   // brightness steps of one LED
STEPS  :: 256;                  // entries of the breath curve
STEP_MS :: 8;                   // so one breath takes STEPS * STEP_MS = 2 s
BREATHS :: 4;
GAMMA  :: 2.2;

make_breath_table :: () -> [STEPS] u8 {
    table: [STEPS] u8;
    for i: 0..STEPS-1 {
        level := (1 - cos(TAU * cast(float64) i / STEPS)) / 2;          // 0 .. 1 .. 0
        table[i] = cast(u8) round(pow(level, GAMMA) * LEVELS);
    }
    return table;
}
BREATH :: #run make_breath_table();

#run {
    // Runs on the host while compiling: a preview of the curve, in the build log.
    bars :: " .:-=+*#%@";
    line: [STEPS / 8] u8;
    for * line  it.* = bars[BREATH[it_index * 8] * (bars.count - 1) / LEVELS];
    print("breathe.jai: brightness curve [%]\n", to_string(line.data, line.count));
};

#assert BREATH[0] == 0 && BREATH[STEPS / 2] == LEVELS;

// Written by main, read by the handler.
duty: [3] u8;
pwm_ticks: u32;   // the handler's count (written by it only)

pwm_handler :: () #c_call {
    mrt_acknowledge(0);
    t := volatile_load(*pwm_ticks);
    volatile_store(*pwm_ticks, t + 1);
    phase := t % LEVELS;
    for 0..2  led_set(cast(Led) it, phase < volatile_load(*duty[it]));
}

main :: () {
    init_leds();
    enable(PERIPH_MRT);
    set_interrupt_handler(IRQ_MRT0, pwm_handler);
    nvic_enable(IRQ_MRT0);
    mrt_start(0, PWM_HZ * LEVELS);
    print("PWM: % levels at % Hz (% interrupts/s), % breaths\n", LEVELS, PWM_HZ, PWM_HZ * LEVELS, BREATHS);

    start := clock_ms();
    for step: 0..BREATHS * STEPS - 1 {
        for 0..2  volatile_store(*duty[it], BREATH[(step + it * STEPS / 3) % STEPS]);
        while clock_ms() - start < cast(u64) (step + 1) * STEP_MS  wait_for_interrupt();
    }

    mrt_stop(0);
    leds_off();
    elapsed := clock_ms() - start;
    ticks := volatile_load(*pwm_ticks);
    print("% interrupts in % ms: % per second\n", ticks, elapsed, ticks * 1000 / cast(u32) elapsed);
}

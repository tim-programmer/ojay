// FRDM-MCXN947 board support shared by the examples (#load "frdm_mcxn947.jai"):
// the RGB LED, peripheral clocks, the NVIC and a vector table in RAM so that
// Jai procedures can be interrupt handlers.
//
// Register addresses come from NXP's MCUXpresso SDK headers for the MCX N947
// (the non-secure aliases, which the runtime uses too). The core runs at
// 48 MHz from the FRO out of reset.
// tools/regs2jai.py can generate complete definitions from those headers;
// the few registers needed here are written out by hand.

#import "Basic";
#import "Hardware";   // ojay extension: volatile_load / volatile_store

CORE_CLOCK_HZ :: 48_000_000;

// #c_call (like led_set, led_toggle and mrt_acknowledge) so that interrupt
// handlers, which have no context, can call them.
write :: inline (address: int, value: u32) #c_call { volatile_store(cast(*u32) address, value); }
read  :: inline (address: int) -> u32        #c_call { return volatile_load(cast(*u32) address); }

// ------------------------------------------------------------ clocks and resets

SYSCON_BASE     :: 0x4000_0000;
PRESETCTRL      :: SYSCON_BASE + 0x100;   // [4]: 1 = held in reset
PRESETCTRLCLR   :: SYSCON_BASE + 0x140;   // [4]: write 1 to release from reset
AHBCLKCTRLSET   :: SYSCON_BASE + 0x220;   // [4]: write 1 to turn a clock on

// Peripherals by (register index, bit). The clock and the reset of a
// peripheral use the same bit.
Peripheral :: struct { index: int; bit: u32; }
PERIPH_PORT0 :: Peripheral.{0, 13};
PERIPH_PORT1 :: Peripheral.{0, 14};
PERIPH_GPIO0 :: Peripheral.{0, 19};
PERIPH_GPIO1 :: Peripheral.{0, 20};
PERIPH_MRT   :: Peripheral.{1, 0};

enable :: (p: Peripheral) {
    mask := cast(u32) 1 << p.bit;
    write(AHBCLKCTRLSET + 4 * p.index, mask);
    write(PRESETCTRLCLR + 4 * p.index, mask);
    while read(PRESETCTRL + 4 * p.index) & mask {}
}

// ------------------------------------------------------------ the RGB LED

PORT_BASE :: int.[0x4011_6000, 0x4011_7000];   // PORT0, PORT1: pin control
PORT_PCR  :: 0x80;                             // [32] pin control registers

GPIO_BASE :: int.[0x4009_6000, 0x4009_8000];   // GPIO0, GPIO1
GPIO_PSOR :: 0x44;   // set output bits
GPIO_PCOR :: 0x48;   // clear output bits
GPIO_PTOR :: 0x4C;   // toggle output bits
GPIO_PDDR :: 0x54;   // direction: 1 = output

Led :: enum u8 { RED; GREEN; BLUE; }

// Where each colour is: port and pin. The LED is active low.
Pin :: struct { port: int; pin: u32; }
LED_PINS :: Pin.[ .{0, 10}, .{0, 27}, .{1, 2} ];

init_leds :: () {
    enable(PERIPH_PORT0); enable(PERIPH_GPIO0);
    enable(PERIPH_PORT1); enable(PERIPH_GPIO1);
    for LED_PINS {
        write(PORT_BASE[it.port] + PORT_PCR + 4 * it.pin, 0);           // MUX 0: GPIO
        write(GPIO_BASE[it.port] + GPIO_PSOR, cast(u32) 1 << it.pin);    // off
        dir := GPIO_BASE[it.port] + GPIO_PDDR;
        write(dir, read(dir) | cast(u32) 1 << it.pin);
    }
}

led_set :: inline (led: Led, on: bool) #c_call {
    p := LED_PINS[cast(int) led];
    write(GPIO_BASE[p.port] + ifx on then GPIO_PCOR else GPIO_PSOR, cast(u32) 1 << p.pin);
}

led_toggle :: inline (led: Led) #c_call {
    p := LED_PINS[cast(int) led];
    write(GPIO_BASE[p.port] + GPIO_PTOR, cast(u32) 1 << p.pin);
}

leds_off :: () { for 0..2  led_set(cast(Led) it, false); }

// ------------------------------------------------------------ interrupts

// The runtime's vector table (in flash, or wherever the image is) has
// handlers only for what the runtime itself uses. To handle another device
// interrupt, the program copies the table to RAM, puts its own handler in,
// and points VTOR at the copy. A handler is a #c_call procedure: the
// Cortex-M saves the caller-saved registers on exception entry, so a C
// function is exactly an interrupt handler. It has no Jai context, so it
// can't print or allocate; it works with globals and registers.

SCB_VTOR   :: 0xE000_ED08;
NVIC_ISER  :: 0xE000_E100;   // [16]: write 1 to enable an interrupt
NVIC_ICPR  :: 0xE000_E280;   // [16]: write 1 to clear a pending interrupt
NVIC_IPR   :: 0xE000_E400;   // [] u8: priorities (the top 3 bits are used)

IRQ_MRT0 :: 30;

Interrupt_Handler :: #type () #c_call;

// 16 core exceptions + the device interrupts up to 47. VTOR needs the table
// aligned to its size rounded up to a power of two.
RAM_VECTOR_COUNT :: 64;
ram_vectors: [RAM_VECTOR_COUNT] u32 #align 256;
ram_vectors_active := false;

set_interrupt_handler :: (irq: int, handler: Interrupt_Handler) {
    if !ram_vectors_active {
        // The runtime's table covers the core exceptions and IRQs 0..39.
        // Interrupts past those get its "unexpected interrupt" handler too.
        runtime_vectors := cast(*u32) read(SCB_VTOR);
        unexpected := runtime_vectors[16];
        for * ram_vectors  it.* = ifx it_index < 16 + 40 then runtime_vectors[it_index] else unexpected;
        disable_interrupts();
        write(SCB_VTOR, cast(u32) cast(int) ram_vectors.data);
        barrier();
        enable_interrupts();
        ram_vectors_active = true;
    }
    assert(irq >= 0 && 16 + irq < RAM_VECTOR_COUNT);
    ram_vectors[16 + irq] = cast(u32) cast(int) cast(*void) handler;
    barrier();
}

nvic_enable :: (irq: int, priority: u8 = 0) {
    volatile_store(cast(*u8) (NVIC_IPR + irq), priority << 5);
    write(NVIC_ICPR + 4 * (irq / 32), cast(u32) 1 << (irq % 32));
    write(NVIC_ISER + 4 * (irq / 32), cast(u32) 1 << (irq % 32));
}

enable_interrupts  :: inline () { #asm { cpsie i } }
disable_interrupts :: inline () { #asm { cpsid i } }
barrier            :: inline () { #asm { dsb; isb } }
// Sleeps until an interrupt (the clock's SysTick wakes it every millisecond).
wait_for_interrupt :: inline () { #asm { wfi } }

// ------------------------------------------------------------ MRT: multi-rate timer

// Four 24-bit down counters at about the core clock's 48 MHz (on the board
// they ran 0.1% to 1% fast against SysTick). Channel n's registers are at
// MRT0_BASE + 0x10 * n.
MRT0_BASE    :: 0x4001_3000;
MRT_INTVAL   :: 0x0;   // reload value; bit 31 = load it now
MRT_CTRL     :: 0x8;   // bit 0 = interrupt enable, bits 2:1 = mode (0: repeat)
MRT_STAT     :: 0xC;   // bit 0 = interrupt flag (write 1 to clear)
MRT_LOAD     :: 0x8000_0000;

// Starts channel `ch` interrupting `hz` times a second.
mrt_start :: (ch: int, hz: int) {
    ticks := CORE_CLOCK_HZ / hz;
    assert(ticks > 0 && ticks < 0x100_0000, "the MRT counts 24 bits");
    base := MRT0_BASE + 0x10 * ch;
    write(base + MRT_CTRL, 1);                                // repeat, interrupt on
    write(base + MRT_INTVAL, MRT_LOAD | cast(u32) ticks);
}

mrt_stop :: (ch: int) {
    base := MRT0_BASE + 0x10 * ch;
    write(base + MRT_INTVAL, MRT_LOAD);   // 0: stopped
    write(base + MRT_CTRL, 0);
    write(base + MRT_STAT, 1);
}

// In a handler: clears channel `ch`'s interrupt. The read back makes sure
// the write has reached the timer before the handler returns; otherwise the
// still-pending interrupt can fire again at once, a spurious extra tick.
mrt_acknowledge :: inline (ch: int) #c_call {
    stat := MRT0_BASE + 0x10 * ch + MRT_STAT;
    write(stat, 1);
    read(stat);
}

// ------------------------------------------------------------ the runtime's clock

// Milliseconds since the clock started (SysTick, which the runtime starts
// at the first call). It is what the Thread module's timeouts use.
runtime :: #system_library "libc";   // (the runtime library, at link time)
__ojay_clock_ms :: () -> u64 #foreign runtime;
clock_ms :: inline () -> u64 { return __ojay_clock_ms(); }

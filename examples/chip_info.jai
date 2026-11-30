// What chip is this? The same program on x86-64 Linux, the FRDM-MCXN947 and
// the ESP32-C6: each CPU identifies itself through its own instructions
// (#asm), and each chip through its ID registers. Then a CRC-32, whose
// table is computed at compile time, checks itself and times itself.
//
// Shows: #if on CPU and OS, #asm for each architecture (cpuid on x86-64,
// mrs on Cortex-M, csrr on RISC-V), #run tables and #assert checks,
// #run,host (code run with the compiler's own CPU and pointer size),
// volatile reads of ID registers (eFuses on the ESP32-C6).

#import "Basic";
#import "Hardware";

// ------------------------------------------------------------ at compile time

// The CRC-32 (IEEE 802.3) lookup table: computed by the compiler, stored in
// the program as a constant (in flash on the MCX N947).
CRC_TABLE :: #run make_crc_table();

make_crc_table :: () -> [256] u32 {
    table: [256] u32;
    for i: 0..255 {
        c := cast(u32) i;
        for 1..8  c = ifx c & 1 then 0xEDB8_8320 ^ (c >> 1) else c >> 1;
        table[i] = c;
    }
    return table;
}

bytes :: (s: string) -> [] u8 {
    v: [] u8;
    v.data = s.data;
    v.count = s.count;
    return v;
}

crc32 :: (data: [] u8, crc: u32 = 0) -> u32 {
    c := ~crc;
    for data  c = CRC_TABLE[(c ^ it) & 0xFF] ^ (c >> 8);
    return ~c;
}

// The standard check value, computed while compiling, with the table above:
// if the table were wrong this would fail at build time, not on the chip.
#assert #run crc32(bytes("123456789")) == 0xCBF4_3926;

// The compiler runs on a 64-bit host even when it targets a 32-bit chip.
HOST_POINTER_BYTES :: #run,host size_of(*void);
HOST_CPU :: #run,host CPU;

// ------------------------------------------------------------ helpers

hex :: (x: u64, digits := 8) -> string {
    DIGITS :: "0123456789abcdef";
    s := talloc_string(digits);
    for 0..digits-1  s[digits - 1 - it] = DIGITS[(x >> (4 * it)) & 0xF];
    return s;
}

talloc_string :: (count: int) -> string {
    s: string;
    s.data = talloc(count);
    s.count = count;
    return s;
}

reg :: inline (address: int) -> u32 { return volatile_load(cast(*u32) address); }

#if OS == .LINUX {
    Timespec :: struct { seconds: s64; nanoseconds: s64; }
    clock_gettime :: (clock: s32, t: *Timespec) -> s32 #foreign libc;
    libc :: #system_library "libc";
    milliseconds :: () -> u64 {
        t: Timespec;
        clock_gettime(1, *t);   // CLOCK_MONOTONIC
        return cast(u64) (t.seconds * 1000 + t.nanoseconds / 1_000_000);
    }
} else {
    __ojay_clock_ms :: () -> u64 #foreign runtime;   // the runtime's clock (SysTick / SYSTIMER)
    runtime :: #system_library "libc";              // (the runtime library, at link time)
    milliseconds :: () -> u64 { return __ojay_clock_ms(); }
}

// ------------------------------------------------------------ the CPU

#if CPU == .X64 {

identify_cpu :: () {
    leaf: u32 = 0;
    b, c, d: u32;
    #asm { leaf === a; b === b; c === c; d === d; cpuid }
    vendor: [12] u8;
    memcpy(vendor.data, *b, 4);
    memcpy(vendor.data + 4, *d, 4);
    memcpy(vendor.data + 8, *c, 4);
    print("cpu:    x86-64, vendor \"%\", highest cpuid leaf %\n", to_string(vendor.data, 12), leaf);
}

identify_chip :: () { print("chip:   (a PC; nothing memory-mapped to read)\n"); }

} else #if CPU == .ARM32 {

identify_cpu :: () {
    // The System Control Block's CPUID register says which Arm core this is.
    cpuid := reg(0xE000_ED00);
    part := (cpuid >> 4) & 0xFFF;
    name := ifx part == 0xD21 then "Cortex-M33" else "an Arm core";
    print("cpu:    % r%p% (CPUID %)\n", name, (cpuid >> 20) & 0xF, cpuid & 0xF, hex(cpuid));

    // Special registers, read with mrs.
    control, primask, msp, msplim: u32;
    #asm {
        mrs control, CONTROL
        mrs primask, PRIMASK
        mrs msp, MSP
        mrs msplim, MSPLIM
    }
    print("        CONTROL %, PRIMASK %, MSP %, MSPLIM % (% bytes of stack left)\n",
          hex(control, 1), primask, hex(msp), hex(msplim), msp - msplim);
}

identify_chip :: () {
    // NXP MCX N947, SYSCON: DEVICE_ID0 (0xFF8) and DIEID (0xFFC).
    device := reg(0x4000_0FF8);
    die := reg(0x4000_0FFC);
    print("chip:   NXP MCX N, DEVICE_ID0 %, DIEID % (major revision %, minor %)\n",
          hex(device), hex(die), (die >> 4) & 0xF, die & 0xF);
}

} else #if CPU == .RISCV32 {

identify_cpu :: () {
    vendor, arch, impl, hart: u32;
    #asm {
        csrr vendor, mvendorid
        csrr arch, marchid
        csrr impl, mimpid
        csrr hart, mhartid
    }
    print("cpu:    RISC-V, mvendorid %, marchid %, mimpid %, hart %\n", hex(vendor), hex(arch), hex(impl), hart);
}

identify_chip :: () {
    // ESP32-C6: the factory MAC address in eFuse block 1 (EFUSE_RD_MAC_SPI_SYS_0/1).
    EFUSE_BASE :: 0x600B_0800;
    mac0 := reg(EFUSE_BASE + 0x44);
    mac1 := reg(EFUSE_BASE + 0x48);
    mac: [6] u8;
    for 0..3  mac[5 - it] = cast(u8) (mac0 >> (8 * it));
    for 0..1  mac[1 - it] = cast(u8) (mac1 >> (8 * it));
    print("chip:   Espressif ESP32-C6, MAC ");
    for mac {
        if it_index  print(":");
        print("%", hex(it, 2));
    }
    print("\n");
}

}

// ------------------------------------------------------------ main

main :: () {
    print("target: CPU %, OS %, % bytes per pointer\n", CPU, OS, size_of(*void));
    print("built:  by a compiler running on %, % bytes per pointer\n", HOST_CPU, HOST_POINTER_BYTES);
    identify_cpu();
    identify_chip();

    // CRC-32 of a buffer, timed with the clock.
    SIZE :: 32 * 1024;
    buffer := NewArray(SIZE, u8);
    for * buffer  it.* = cast(u8) (it_index * 7 + (it_index >> 8));
    rounds := 0;
    crc: u32;
    start := milliseconds();
    elapsed: u64;
    while true {
        crc = crc32(buffer);
        rounds += 1;
        elapsed = milliseconds() - start;
        if elapsed >= 500  break;
    }
    print("crc32:  \"123456789\" -> %, % KB buffer -> %, % KB/s\n",
          hex(crc32(bytes("123456789"))), SIZE / 1024, hex(crc),
          cast(u64) rounds * SIZE / 1024 * 1000 / elapsed);
    array_free(buffer);
}

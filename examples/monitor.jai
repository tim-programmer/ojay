// A tiny interactive monitor on the console: read and write memory-mapped
// registers, switch the LEDs, time things, all from a terminal.
//
// On the boards the console is semihosting when run under a debugger
// (tools/run_mcxn947.py, tools/run_esp32c6.py: type into the runner), and
// otherwise the MCX N947's UART (the MCU-Link's virtual COM port, 115200
// baud) or the ESP32-C6's USB Serial/JTAG port. A serial terminal doesn't
// echo what is typed; `echo on` makes the monitor do it.
//
//   > peek 0x40000ff8 2          read words (bare metal)
//   > poke 0x40096048 0x400      write a word (on the MCX N947: red LED on)
//   > led green toggle           the RGB LED (FRDM-MCXN947)
//   > uptime
//   > sum 1 2 0x10
//   > quit 3                     exit with status 3
//
// Shows: the Console module, parsing with the String module, #if for what
// a target has, volatile access to any address, #load of board support.

#import "Basic";
#import "String";
#import "Console";
#import "Hardware";

HAS_LEDS :: CPU == .ARM32;   // the FRDM-MCXN947
#if HAS_LEDS  #load "frdm_mcxn947.jai";

#if OS == .NONE && !HAS_LEDS {   // (frdm_mcxn947.jai declares these too)
    __ojay_clock_ms :: () -> u64 #foreign runtime;
    runtime :: #system_library "libc";
}

echo := false;

Command :: struct {
    name: string;
    usage: string;
    run: (args: [] string) -> bool;   // false: wrong arguments
}

commands := Command.[
    .{"help",   "",                           cmd_help},
    .{"peek",   "<address> [words]",          cmd_peek},
    .{"poke",   "<address> <value>",          cmd_poke},
    .{"led",    "red|green|blue|all on|off|toggle", cmd_led},
    .{"uptime", "",                           cmd_uptime},
    .{"sum",    "<numbers...>",               cmd_sum},
    .{"echo",   "on|off",                     cmd_echo},
    .{"quit",   "[status]",                   cmd_quit},
];

main :: () {
    print("ojay monitor on %/% - 'help' lists the commands\n", CPU, OS);
    #if HAS_LEDS  init_leds();
    #if OS == .NONE  __ojay_clock_ms();   // starts the runtime's clock
    while true {
        print("> ");
        line, ok := read_line();
        if !ok { print("\n(end of input)\n"); break; }
        words := split(trim(line), #char " ");
        args: [..] string;
        for words  if it.count  array_add(*args, it);
        if args.count  run_command(args);
        array_free(words);
        array_free(args);
        free(line);
        reset_temporary_storage();
    }
}

run_command :: (args: [] string) {
    for commands {
        if it.name != args[0]  continue;
        rest: [] string;
        rest.data = args.data + 1;
        rest.count = args.count - 1;
        if !it.run(rest)  print("usage: % %\n", it.name, it.usage);
        return;
    }
    print("unknown command '%' (try 'help')\n", args[0]);
}

// ------------------------------------------------------------ commands

cmd_help :: (args: [] string) -> bool {
    for commands  print("  % %\n", it.name, it.usage);
    return true;
}

cmd_peek :: (args: [] string) -> bool {
    #if OS != .NONE {
        print("peek only works on bare metal (here a wrong address would crash the process)\n");
        return true;
    } else {
        if args.count < 1 || args.count > 2  return false;
        address, ok := parse_number(args[0]);
        if !ok  return false;
        count := 1;
        if args.count == 2 {
            count, ok = parse_number(args[1]);
            if !ok || count < 1  return false;
        }
        address &= ~3;
        for 0..count-1 {
            a := address + 4 * it;
            if it % 4 == 0 {
                if it  print("\n");
                print("%:", hex(cast(u64) a));
            }
            print(" %", hex(cast(u64) volatile_load(cast(*u32) a)));
        }
        print("\n");
        return true;
    }
}

cmd_poke :: (args: [] string) -> bool {
    #if OS != .NONE {
        print("poke only works on bare metal\n");
        return true;
    } else {
        if args.count != 2  return false;
        address, ok1 := parse_number(args[0]);
        value, ok2 := parse_number(args[1]);
        if !ok1 || !ok2  return false;
        volatile_store(cast(*u32) (address & ~3), cast,no_check(u32) value);
        return true;
    }
}

cmd_led :: (args: [] string) -> bool {
    #if !HAS_LEDS {
        print("this board has no LEDs the monitor knows of\n");
        return true;
    } else {
        if args.count != 2  return false;
        first, last := -1, -1;
        if args[0] == {
            case "red";   first, last = 0, 0;
            case "green"; first, last = 1, 1;
            case "blue";  first, last = 2, 2;
            case "all";   first, last = 0, 2;
        }
        if first < 0  return false;
        if args[1] != "on" && args[1] != "off" && args[1] != "toggle"  return false;
        for first..last {
            led := cast(Led) it;
            if args[1] == "toggle"  led_toggle(led);
            else                    led_set(led, args[1] == "on");
        }
        return true;
    }
}

cmd_uptime :: (args: [] string) -> bool {
    #if OS == .NONE {
        ms := __ojay_clock_ms();
        print("up % ms (% s)\n", ms, ms / 1000);
    } else {
        print("uptime is for the boards\n");
    }
    return true;
}

cmd_sum :: (args: [] string) -> bool {
    total := 0;
    for args {
        n, ok := parse_number(it);
        if !ok  return false;
        total += n;
    }
    print("% (0x%)\n", total, hex(cast,no_check(u64) total, 0));
    return true;
}

cmd_echo :: (args: [] string) -> bool {
    if args.count != 1 || (args[0] != "on" && args[0] != "off")  return false;
    echo = args[0] == "on";
    return true;
}

cmd_quit :: (args: [] string) -> bool {
    status := 0;
    if args.count {
        ok: bool;
        status, ok = parse_number(args[0]);
        if !ok  return false;
    }
    print("bye\n");
    exit(cast(s32) status);
    return true;
}

// ------------------------------------------------------------ helpers

// A decimal number, or a hexadecimal one with 0x.
parse_number :: (s: string) -> int, bool {
    t := s;
    base := 10;
    if starts_with(t, "0x") || starts_with(t, "0X") { advance(*t, 2); base = 16; }
    value, ok, rest := string_to_int(t, base);
    return value, ok && rest.count == 0;
}

// `digits` hex digits (0: as many as needed).
hex :: (x: u64, digits := 8) -> string {
    if digits == 0 {
        digits = 1;
        while digits < 16 && (x >> (4 * digits))  digits += 1;
    }
    DIGITS :: "0123456789abcdef";
    s: string;
    s.data = talloc(digits);
    s.count = digits;
    for 0..digits-1  s[digits - 1 - it] = DIGITS[(x >> (4 * it)) & 0xF];
    return s;
}

// A line of input. With echo on, read a byte at a time and echo it, with
// backspace working, as a serial terminal needs.
read_line :: () -> string, bool {
    if !echo  return console_read_line();
    line: [..] u8;
    while true {
        c: u8;
        if console_read(*c, 1) <= 0 {
            if line.count == 0  return "", false;
            break;
        }
        if c == #char "\n"  break;
        if c == 8 || c == 127 {
            if line.count { line.count -= 1; print("\x08 \x08"); }
            continue;
        }
        if c < 32  continue;
        array_add(*line, c);
        print("%", to_string(*c, 1));
    }
    print("\n");
    return to_string(line.data, line.count), true;
}

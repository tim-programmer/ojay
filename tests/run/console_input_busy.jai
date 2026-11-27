// STDIN: the first line of input, sent while the program is busy
// STDIN: a second line, 0123456789 0123456789 0123456789 0123456789
// STDIN: a third line, abcdefghijklmnopqrstuvwxyz ABCDEFGHIJKLMNOPQRSTUVWXYZ
// STDIN: and the last line
// Console input that arrives while the program does something else is kept
// (on the MCX N947's UART console the receive interrupt fills a ring buffer;
// a polled UART would lose what does not fit in its FIFO). The board runner
// starts sending once the program has printed "ready".
#import "Basic";
#import "Console";
#import "Hardware";

main :: () {
    print("ready\n");
    // Busy for a while (about 0.3 s on the MCX N947 at -O2, 2 s at -O0): longer
    // than the board runner takes to send the input.
    sink: u32;
    for 1..3_000_000  volatile_store(*sink, cast(u32) it);
    lines := 0;
    while true {
        line, ok := console_read_line();
        if !ok  break;
        lines += 1;
        print("% (%): %\n", lines, line.count, line);
    }
    print("% lines\n", lines);
}

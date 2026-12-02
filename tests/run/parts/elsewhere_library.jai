// Compiled into an object of its own and linked with tests/run/elsewhere_procedures.jai:
// procedures exported with ojay's calling convention (#program_export without #c_call).
#import "Basic";

Point :: struct { x, y: float64; z: int; }

scale :: (p: Point, k: float64) -> Point, string #program_export "lib_scale" {
    log_line(tprint("scaling by %", k));
    return .{p.x * k, p.y * k, p.z + 1}, "scaled";
}

sum :: (values: [] int, extra := 0) -> int #program_export {
    total := extra;
    for values total += it;
    return total;
}

log_line :: (s: string) { print("library: %\n", s); }

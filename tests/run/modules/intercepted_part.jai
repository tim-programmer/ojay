// The program of compiler_intercept_workspace.jai's workspace (add_build_file).
#import "Basic";

Pair :: struct @describe { left: s32; right: float; }
Mode :: enum u8 { OFF; ON; }

double_it :: (x: s32) -> s32 @export { return x * 2; }
triple_it :: (x: s32) -> s32 @export { return x * 3; }
not_exported :: (x: s32) -> s32 { return x; }

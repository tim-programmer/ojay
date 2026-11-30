// #load inside a top-level #if: the file's declarations exist only when the
// branch is taken (Jai's `#if OS == .WINDOWS  #load "windows.jai";`). Each
// branch may load the same file, and files loaded there keep their own
// #load's and #scope_file.
#import "Basic";

#if CPU == .ARM32        { #load "modules/load_if_arm.jai";   EXPECTED :: "arm"; }
else #if CPU == .RISCV32 { #load "modules/load_if_riscv.jai"; EXPECTED :: "riscv"; }
else                     { #load "modules/load_if_other.jai"; EXPECTED :: "other"; }

#if false  #load "modules/load_if_common.jai";
else { #load "modules/load_if_common.jai"; }

// A false branch's file would clash with these.
#if false  #load "modules/load_if_clash.jai";
clash :: "main's clash";
private :: "main's private";

main :: () {
    print("the CPU's file: %\n", which() == EXPECTED);
    print("% %\n", common(), nested_deeper);
    print("%, %\n", clash, private);
}

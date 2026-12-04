// FreeType 2 font-rendering bindings for Linux (x86-64 and AArch64).
//
// Linking: `ld.lld` honors `.deplibs` (`libfreetype`); with GNU ld, pass
// `-lfreetype`.

#assert OS == .LINUX && (CPU == .X64 || CPU == .ARM64), "the FreeType module is for Linux on x86-64 and AArch64";

#load "bindings.jai";

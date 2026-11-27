// ERROR: #asm: register 't' is declared twice
f :: () { #asm { t: gpr; mov t:, 1 } }
main :: () { f(); }

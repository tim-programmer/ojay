// ERROR: an #elsewhere procedure has ojay's calling convention; a C function is declared #foreign
f :: () #c_call #elsewhere;
main :: () { f(); }

// ERROR: an #elsewhere procedure cannot be #program_export
f :: () #elsewhere #program_export;
main :: () { f(); }

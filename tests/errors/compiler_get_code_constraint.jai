// ERROR: compiler_get_code: a Code_Ident with a constraint (or INTERFACE) must be POLYMORPHIC ($T)
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root, all := compiler_get_nodes(#code (a: $T/Into) -> T { return a; });
    for all  if it.kind == .IDENT { i := cast(*Code_Ident) it; if i.constraint  i.ident_flags = 0; }
    return compiler_get_code(root);
}
Into :: struct {}
f :: #insert #run bad();
main :: () {}

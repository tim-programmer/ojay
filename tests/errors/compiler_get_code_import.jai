// ERROR: compiler_get_code: #import "Math" where the code did not have it
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root, all := compiler_get_nodes(#code { #import "Basic"; });
    for all  if it.kind == .LITERAL { l := cast(*Code_Literal) it; l._string = "Math"; }
    return compiler_get_code(root);
}
main :: () { #insert #run bad(); }

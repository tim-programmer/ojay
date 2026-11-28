// ERROR: compiler_get_code: Code_Procedure_Header.arguments must be Code_Declarations
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root := cast(*Code_Procedure_Header) compiler_get_nodes(#code (x: int) -> int { return x; });
    root.arguments[0] = cast(*Code_Declaration) root.returns[0].type_inst;
    return compiler_get_code(root);
}
main :: () { f := #insert #run bad(); }

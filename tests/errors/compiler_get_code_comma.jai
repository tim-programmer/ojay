// ERROR: compiler_get_code: a Code_Comma_Separated_Arguments outside a parallel assignment or a Code_Compound_Declaration
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root := compiler_get_nodes(#code { a, b = 1, 2; });
    assignment := cast(*Code_Binary_Operator) (cast(*Code_Block) root).statements[0];
    return compiler_get_code(assignment.left);
}
main :: () { a, b := 0, 0; x := #insert #run bad(); }

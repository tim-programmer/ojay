// ERROR: compiler_get_code: some members of a Code_Compound_Declaration have an expression and some do not
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root := compiler_get_nodes(#code { a, b: int; });
    d := cast(*Code_Compound_Declaration) (cast(*Code_Block) root).statements[0];
    one := New(Code_Literal);
    one.kind = .LITERAL;
    one.value_type = .INTEGER;
    one._s64 = 1;
    d.members[0].expression = one;
    return compiler_get_code(root);
}
main :: () { #insert #run bad(); }

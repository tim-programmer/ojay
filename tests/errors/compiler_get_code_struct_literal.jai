// ERROR: compiler_get_code: a STRUCT Code_Literal without struct_literal_info
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    l := New(Code_Literal);
    l.kind = .LITERAL;
    l.value_type = .STRUCT;
    return compiler_get_code(l);
}
main :: () { x := #insert #run bad(); }

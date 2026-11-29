// ERROR: compiler_get_code: `..` (operator SPREAD) is only allowed as an argument
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    x := New(Code_Ident);
    x.kind = .IDENT;
    x.name = "numbers";
    u := New(Code_Unary_Operator);
    u.kind = .UNARY_OPERATOR;
    u.operator_type = xx Operator_Type.SPREAD;
    u.subexpression = x;
    return compiler_get_code(u);
}
main :: () { numbers: [] int; x := #insert #run bad(); }

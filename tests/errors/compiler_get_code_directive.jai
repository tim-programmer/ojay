// ERROR: compiler_get_code: a Code_Directive named 'foreign', which is not one ojay makes nodes of
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    d := New(Code_Directive);
    d.kind = .DIRECTIVE;
    d.name = "foreign";
    return compiler_get_code(d);
}
main :: () { x := #insert #run bad(); }

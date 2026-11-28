// ERROR: compiler_get_code: #run needs an expression (Code_Directive.expression)
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    d := New(Code_Directive);
    d.kind = .DIRECTIVE;
    d.name = "run";
    return compiler_get_code(d);
}
main :: () { x := #insert #run bad(); }

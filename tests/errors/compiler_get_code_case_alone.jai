// ERROR: compiler_get_code: a Code_Case outside a switch
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root := compiler_get_nodes(#code if x == { case 1; print("one\n"); });
    switch := cast(*Code_If) (cast(*Code_Block) root).statements[0];
    cases := cast(*Code_Block) switch.then_block;
    return compiler_get_code(cases.statements[0]);
}
main :: () { x := 1; #insert #run bad(); }

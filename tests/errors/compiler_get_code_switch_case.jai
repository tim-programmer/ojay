// ERROR: compiler_get_code: a switch's then_block must hold only Code_Case nodes
#import "Basic";
#import "Compiler";
bad :: () -> Code #compiler {
    root := compiler_get_nodes(#code if x == { case 1; print("one\n"); });
    switch := cast(*Code_If) (cast(*Code_Block) root).statements[0];
    cases := cast(*Code_Block) switch.then_block;
    cases.statements[0] = compiler_get_nodes(#code print("not a case\n"));
    return compiler_get_code(root);
}
main :: () { x := 1; #insert #run bad(); }

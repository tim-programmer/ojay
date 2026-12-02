// `x: T #elsewhere [library] ["symbol"];`: a global defined outside the program
// (here in elsewhere.c), and the procedure directives #entry_point and #no_call.
#import "Basic";

shared_counter: s32 #elsewhere;
renamed: [3] u16 #elsewhere "c_side_table";

start :: () #entry_point;   // without a body: a procedure that calls main
helper :: () #no_call { }   // only a flag (Code_Procedure_Header.Flags.NO_CALL)

ran := false;

main :: () {
    if ran return;
    ran = true;
    shared_counter += 41;
    print("% %\n", shared_counter, renamed);
    renamed[2] = 99;
    print("%\n", c_side_sum());
    start();  // main again (returns at once)
    helper();
}

c_side_sum :: () -> s32 #foreign;

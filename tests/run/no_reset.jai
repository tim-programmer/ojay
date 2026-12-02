// `#no_reset` globals: what #run code leaves in them is their value in the
// next #run and in the program. Other globals start over in each #run.
#import "Basic";

counter: int #no_reset;
names: [..] string #no_reset;
table: [4] u8 #no_reset = ---;
plain := 5;

bump :: () {
    counter += 1;
    plain += 1;
    array_add(*names, tprint("entry %", counter));
}

#run bump();
#run bump();
#run {
    bump();
    for * table it.* = cast(u8) (it_index * 3);
    print("compile time: % %\n", counter, plain);
}

main :: () {
    print("% % %\n", counter, plain, names);
    array_add(*names, "at run time");  // grows into new memory (the baked items are copied)
    print("%\n", names);
    print("%\n", table);
}
// COMPILE_OUTPUT: compile time: 3 6

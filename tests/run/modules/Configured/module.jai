// A module with parameters (tests/run/module_parameters.jai).
#module_parameters (LOUD := false, COUNT: s64 = 1, PREFIX := "Hello") (TRACE := false);
#import "Basic";

Shape :: struct { sides: s64 = COUNT; }

greet :: (name: string) {
    for 1..COUNT {
        #if LOUD  print("%, %!\n", PREFIX, name);
        else      print("%, %.\n", PREFIX, name);
    }
    #if TRACE  print("(traced)\n");
}

instances := 0;  // each instance has its own globals
count_instance :: () -> int { instances += 1; return instances; }

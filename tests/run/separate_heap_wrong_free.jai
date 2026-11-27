// EXIT: 1
// Freeing a block in a separate heap it did not come from stops the program
// (with a message on stderr), as a bad free on the default heap does.
#import "Basic";

main :: () {
    a := Allocator.{default_allocator_proc, default_allocator_proc(.CREATE_HEAP, 0, 0, null, null)};
    b := Allocator.{default_allocator_proc, default_allocator_proc(.CREATE_HEAP, 0, 0, null, null)};
    p := alloc(10, a);
    print("freeing in the wrong heap\n");
    free(p, b);
    print("not reached\n");
}

// #module_parameters: an import's first argument list makes an instance of
// the module (one per distinct set of values; constants inside it); the second list
// sets the program parameters, which every instance shares.
#import "Basic";

N :: 2;
Loud :: #import "Configured"(LOUD = true, COUNT = N)(TRACE = true);
Default :: #import "Configured";
Hi :: #import "Configured"(PREFIX = "Hi");
Hi_Again :: #import "Configured"(PREFIX = "Hi");   // the same list: the same instance

main :: () {
    Loud.greet("Ada");
    Default.greet("Bob");
    Hi.greet("Cy");
    a: Loud.Shape;
    b: Default.Shape;
    print("% % %\n", a.sides, b.sides, Loud.COUNT + Default.COUNT);
    print("% %\n", type_of(Loud.LOUD), Hi.PREFIX);
    Hi.count_instance();
    print("% % %\n", Hi_Again.count_instance(), Default.count_instance(), Loud.count_instance());
}

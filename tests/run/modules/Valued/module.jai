// A module whose parameters' defaults use declarations of its #module_parameters
// block (tests/run/module_parameters_values.jai).
#module_parameters (N := DEFAULT_N, NAME := "m") {
    DEFAULT_N :: 2 + 1;
}
#import "Basic";

Buffer :: struct { items: [N] int; }

count := 0;
bump :: () -> int { count += 1; return count; }

#run print("instance N=% NAME=%\n", N, NAME);  // once per instance

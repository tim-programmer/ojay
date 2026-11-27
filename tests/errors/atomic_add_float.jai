// ERROR: atomic_add needs an integer of 1, 2, 4 or 8 bytes
#import "Thread";
main :: () { f: float = 1; atomic_add(*f, 2); }

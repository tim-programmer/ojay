// Added to the program by compiler_add_build_file.jai (add_build_file from a
// top-level #run): its own #import and #load work as in any file.
#import "String";
#load "build_file_loaded.jai";

shout :: (s: string) -> string { return to_upper_copy(s); }

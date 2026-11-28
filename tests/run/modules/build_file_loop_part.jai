// Added by compiler_add_build_file.jai's message loop (add_build_file).
#import "Hash_Table";

looked_up :: () -> int {
    t: Table(string, int);
    table_set(*t, "seven", 7);
    v, found := table_find(*t, "seven");
    return ifx found then v else -1;
}

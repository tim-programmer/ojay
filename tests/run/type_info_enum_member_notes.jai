// Notes on enum members (`RED @Primary;`): Type_Info_Enum.member_notes, one
// [] string per member, parallel to names (empty for a member without notes).
#import "Basic";

Color :: enum u8 @Palette {
    RED @Primary @Warm;
    GREEN :: 5 @Primary;
    ORANGE;
    BLUE @Primary @Cool;
}

Plain :: enum { A; B; }

show :: (info: *Type_Info_Enum) {
    print("% (% member notes):\n", info.name, info.member_notes.count);
    for info.names {
        print("  % =", it);
        print(" %", info.values[it_index]);
        if info.member_notes.count  for note: info.member_notes[it_index]  print(" @%", note);
        print("\n");
    }
}

count_primary :: () -> int {
    n := 0;
    info := type_info(Color);
    for info.member_notes  for note: it  if note == "Primary"  n += 1;
    return n;
}

main :: () {
    show(type_info(Color));
    show(type_info(Plain));
    print("enum notes: %\n", type_info(Color).notes);
    primary :: #run count_primary();
    print("primary colors: %\n", primary);
}

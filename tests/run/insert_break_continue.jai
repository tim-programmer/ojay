// The options of `#insert (...) body;` in a for_expansion: `break = ...` and
// `continue = ...` replace a break / continue of the loop in the body (as
// `remove = ...` does for `remove it`), each a block or one statement.
#import "Basic";

List :: struct { items: [..] int; }

// Counts what the loop body skipped with continue, and says when it stopped.
Stats :: struct { skipped: int; stopped_at := -1; }
stats: Stats;

for_expansion :: (list: *List, body: Code, flags: For_Flags) #expand {
    i := 0;
    while i < list.items.count {
        defer i += 1;
        `it := list.items[i];
        `it_index := i;
        #insert (break = { stats.stopped_at = i; break; },
                 continue = { stats.skipped += 1; continue; },
                 remove = array_ordered_remove_by_index(*list.items, i)) body;
    }
}

// A view whose for_expansion turns `break` into skipping to the end of a
// group of 3 items, and `continue` into counting without jumping (the body
// goes on after it).
Groups :: struct { values: [] int; }
for_expansion :: (g: Groups, body: Code, flags: For_Flags) #expand {
    for group_start: 0..(g.values.count - 1) / 3 {
        for j: 0..2 {
            index := group_start * 3 + j;
            if index >= g.values.count  break;
            `it := g.values[index];
            `it_index := index;
            #insert (break = break j, continue = stats.skipped += 1) body;
        }
    }
}

sum_until :: (limit: int) -> int {
    list: List;
    for 1..10  array_add(*list.items, it);
    total := 0;
    for list {
        if it > limit  break;
        total += it;
    }
    return total;
}

main :: () {
    list: List;
    for 1..10  array_add(*list.items, it * 10);

    for list {
        if it % 20 == 0  continue;   // the macro counts these
        if it > 70  break;           // the macro records where
        print("% ", it);
    }
    print("\nskipped %, stopped at %\n", stats.skipped, stats.stopped_at);

    // A break or continue of a loop inside the body is that loop's own.
    for list {
        if it_index > 1  break;
        for k: 0..5 {
            if k == 1  continue;
            if k == 3  break;
            print("(% %) ", it, k);
        }
    }
    print("\nstopped at %\n", stats.stopped_at);

    // A named iterator: `break x` / `continue x` of this loop are replaced too.
    stats = .{};
    for x: list {
        for 0..0 {
            if x == 30  continue x;
            if x == 50  break x;
        }
        print("% ", x);
    }
    print("\nskipped %, stopped at %\n", stats.skipped, stats.stopped_at);

    for list  if it == 40 || it == 60  remove it;
    print("after remove: %\n", list.items);

    g := Groups.{.[1, 2, 3, 4, 5, 6, 7, 8]};
    stats = .{};
    for g {
        if it % 3 == 2  break;      // the rest of this group
        if it == 4  continue;       // counted, and printed all the same
        print("% ", it);
    }
    print("\nskipped %\n", stats.skipped);

    print("at compile time: %\n", #run sum_until(4));
}

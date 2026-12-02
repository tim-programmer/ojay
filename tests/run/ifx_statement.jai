// `ifx c then x = 1 else x = 2;`: an ifx whose branches assign is an if statement.
#import "Basic";

main :: () {
    a := 3;
    x: int;
    s: string;
    ifx a > 2 then x = 1 else x = 2;
    print("%\n", x);
    ifx a > 5 then x += 10 else s = "small";   // one branch may assign and the other not
    print("% %\n", x, s);
    ifx a == 3 then print("three\n") else print("other\n");   // calls: an ifx expression statement
    p, q: int;
    ifx a then p, q = 1, 2 else p, q = 3, 4;
    print("% %\n", p, q);
    print("%\n", ifx a > 1 then "big" else "tiny");
}

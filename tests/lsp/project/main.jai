#import "Basic";
#import "Shapes";
#load "part.jai";

Color :: enum u8 { RED; GREEN; BLUE; }

LIMIT :: 10;
counter: int;

add :: (a: int, b: int) -> int {
    return a + b;
}

main :: () {
    p: Point;
    p.x = 3;
    total := add(p.x, LIMIT);
    c := Color.GREEN;
    print("% % %\n", total, c, area(Square.{side = 4}));
    helper();
}

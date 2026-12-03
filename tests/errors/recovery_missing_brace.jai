// ERROR: expected procedure body, found 'r'
// ERRORS: 1
// A missing '{' spills the body to the top level: one error, not one per statement.
trim :: (s: string) -> string
    r := s;
    r.count -= 1;
    return r;
}
main :: () {}

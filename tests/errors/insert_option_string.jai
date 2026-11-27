// ERROR: #insert (remove / break / continue = ...) needs a Code value, not a string
main :: () {
    x := 0;
    while x < 3 {
        #insert (continue = x += 2) "x += 1;";
    }
}

// min, max and abs: written in Jai, shared by modules Basic (min, max) and
// Math (min, max, abs), and used by the Preload. They are one declaration
// each, so a program that imports both modules sees one overload set, not
// two equal ones.

// The smaller of a and b (a when they are equal).
min :: inline (a: $T, b: T) -> T #modify { return is_number(T), "min needs numbers"; } {
    if b < a  return b;
    return a;
}

// The larger of a and b (a when they are equal).
max :: inline (a: $T, b: T) -> T #modify { return is_number(T), "max needs numbers"; } {
    if b > a  return b;
    return a;
}

// The absolute value of x (S64_MIN and the like stay negative: they have no positive counterpart).
abs :: inline (x: $T) -> T #modify { return is_number(T), "abs needs numbers"; } {
    if x < 0  return -x;
    return x;
}

#scope_file

// Integers and floats, and distinct types made from them.
is_number :: (t: Type) -> bool {
    info := cast(*Type_Info) t;
    while info.type == .VARIANT  info = (cast(*Type_Info_Variant) info).variant_of;
    return info.type == .INTEGER || info.type == .FLOAT;
}

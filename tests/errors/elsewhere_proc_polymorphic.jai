// ERROR: an #elsewhere procedure cannot be polymorphic
f :: (x: $T) #elsewhere;
main :: () { f(1); }

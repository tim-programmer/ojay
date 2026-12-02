// ERROR: #caller_code is a Code, but parameter 'c' has type s64
m :: (c: int = #caller_code) #expand {}
main :: () { m(); }

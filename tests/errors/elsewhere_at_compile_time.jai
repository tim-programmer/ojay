// ERROR: 'outside' is declared #elsewhere: it does not exist at compile time
outside: int #elsewhere;
N :: #run outside + 1;
main :: () {}

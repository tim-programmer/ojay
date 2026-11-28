// Module Compiler: compiler_get_nodes gives typechecked nodes. Each node's
// `type` is its type where the code was written, and an identifier's
// resolved_declaration is the Code_Declaration of what it names (a local, a
// global, a procedure, or a declaration of the code itself). Code that does not
// check there (an undeclared name) leaves those parts with a null type.
// COMPILE_OUTPUT: #run node: s64
// COMPILE_OUTPUT: twice(n) + limit * cast(int) scale : s64
// COMPILE_OUTPUT: twice(n) : s64
// COMPILE_OUTPUT: twice : (s64) -> s64 -> twice (line 46, PROCEDURE_HEADER)
// COMPILE_OUTPUT: n : s64 -> n (line 84, s64)
// COMPILE_OUTPUT: limit * cast(int) scale : s64
// COMPILE_OUTPUT: limit : s64 -> limit (line 43, s64)
// COMPILE_OUTPUT: cast(int) scale : s64
// COMPILE_OUTPUT: int : Type
// COMPILE_OUTPUT: scale : float32 -> scale (line 44, float32)
// COMPILE_OUTPUT: p.x > 0 && n != 2 : bool
// COMPILE_OUTPUT: p.x > 0 : bool
// COMPILE_OUTPUT: p.x : s64
// COMPILE_OUTPUT: p : Point -> p (line 85, Point)
// COMPILE_OUTPUT: x : s64
// COMPILE_OUTPUT: 0 : s64
// COMPILE_OUTPUT: n != 2 : bool
// COMPILE_OUTPUT: n : s64 -> n (line 84, s64)
// COMPILE_OUTPUT: 2 : s64
// COMPILE_OUTPUT: k := n + 1; : s64
// COMPILE_OUTPUT: n + 1 : s64
// COMPILE_OUTPUT: n : s64 -> n (line 84, s64)
// COMPILE_OUTPUT: 1 : s64
// COMPILE_OUTPUT: k += twice(k) : -
// COMPILE_OUTPUT: k : s64 -> k (line 88, s64)
// COMPILE_OUTPUT: twice(k) : s64
// COMPILE_OUTPUT: twice : (s64) -> s64 -> twice (line 46, PROCEDURE_HEADER)
// COMPILE_OUTPUT: k : s64 -> k (line 88, s64)
// COMPILE_OUTPUT: undeclared + n : -
// COMPILE_OUTPUT: undeclared : -
// COMPILE_OUTPUT: n : -
// COMPILE_OUTPUT: float32 x2 = 2
// COMPILE_OUTPUT: s64 x2 = 4
#import "Basic";
#import "Compiler";
#import "Program_Print";

limit :: 10;
scale: float = 1.5;
Point :: struct { x, y: int; }
twice :: (v: int) -> int { return v * 2; }

// Prints each node with its type and, for identifiers, what they name.
show :: (c: Code) #expand {
    #insert -> string {
        root, all := compiler_get_nodes(c);
        for all {
            if it.kind == .BLOCK  continue;
            text := expression_to_string(it);
            decl := "";
            if it.kind == .IDENT {
                r := (cast(*Code_Ident) it).resolved_declaration;
                if r {
                    what := ifx r.expression && r.expression.kind == .PROCEDURE_HEADER then "PROCEDURE_HEADER"
                            else tprint("%", cast(Type) r.type);
                    decl = tprint(" -> % (line %, %)", r.name, r.l0, what);
                }
            }
            type := "-";
            if it.type  type = tprint("%", cast(Type) it.type);
            print("% : %", text, type); print("%\n", decl);
        }
        return "";
    }
}

// A macro that generates different code depending on its argument's type.
doubled :: (c: Code) -> string #expand {
    #insert -> string {
        root := compiler_get_nodes(c);
        t := cast(Type) root.type;
        print("% x2 = %\n", t, (cast(*Code_Literal) (cast(*Code_Binary_Operator) root).right)._s64);
        if t == float  return "return \"float\";";
        return "return \"integer\";";
    }
}

main :: () {
    n := 3;
    p: Point;
    show(twice(n) + limit * cast(int) scale);
    show(p.x > 0 && n != 2);
    show(#code { k := n + 1; k += twice(k); });
    show(undeclared + n);
    f: float = 1.5;
    print("%\n", doubled(f * 2));
    print("%\n", doubled(n + 4));
}

// Checking code for compiler_get_nodes runs nothing: the #run is typed, not run.
noisy :: () -> int { print("noisy ran\n"); return 1; }
#run print("#run node: %\n", cast(Type) compiler_get_nodes(#code #run noisy()).type);

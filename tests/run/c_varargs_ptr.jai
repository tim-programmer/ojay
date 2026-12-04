// Variadic `#c_call` procedure pointers, address-of procedure pointer
// variables (`*fn_var` -> `*ProcType`), and nested `#c_call` return types.
#import "Basic";

Var_Sum_Fn :: #type (count: s32, args: ..) -> s64 #c_call;
Unary_Fn   :: #type (x: s32) -> s32 #c_call;
Getter_Fn  :: #type (which: s32) -> #type (s32) -> s32 #c_call #c_call;

c_var_sum      :: (count: s32, args: ..) -> s64 #foreign;
get_var_sum    :: () -> Var_Sum_Fn #foreign;
get_dispatcher :: () -> Getter_Fn #foreign;
write_slot     :: (slot: *Var_Sum_Fn) #foreign;

Table :: struct {
    sum: Var_Sum_Fn;
    get: Getter_Fn;
}

g_sum: Var_Sum_Fn;

jai_double :: (x: s32) -> s32 #c_call {
    return x * 2;
}

check_addr_ct :: () -> s32 {
    f: Unary_Fn = jai_double;
    pf: *Unary_Fn = *f;
    c_ref: Unary_Fn = *jai_double;
    return pf.*(7) + c_ref(5);
}

CT_ADDR :: #run check_addr_ct();

main :: () {
    print("ct=%\n", CT_ADDR);

    // Local variadic #c_call proc pointer
    fn := get_var_sum();
    print("local=%\n", fn(4, 10, 20, 30, 40));

    // Global & address-of proc var passed to C out-parameter
    write_slot(*g_sum);
    print("global=%\n", g_sum(3, 5, 6, 7));

    // Struct member variadic proc pointer & nested #c_call getter
    tbl: Table;
    tbl.sum = c_var_sum;
    tbl.get = get_dispatcher();
    print("struct=%\n", tbl.sum(2, -10, 25));

    p_sum: *Var_Sum_Fn = *tbl.sum;
    print("deref=%\n", p_sum.*(3, 1, 2, 3));

    f0 := tbl.get(0);
    f1 := tbl.get(1);
    print("nested=% %\n", f0(12), f1(12));

    // Address of procedure constant still decays to proc type; address of proc var is *ProcType
    u: Unary_Fn = *jai_double;
    pu: *Unary_Fn = *u;
    print("addr=% %\n", u(9), pu.*(11));
}

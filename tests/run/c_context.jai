// `#Context`: default-initialized `Context` with its own stack-backed
// `Temporary_Storage` (cleaned up on scope exit) for `#c_call` callbacks and
// `#run`.
#import "Basic";

#add_context custom_tag: s64 = 777;

c_call_exported :: (n: s32) -> s32 #foreign;
c_call_fn :: (cb: (s32) -> s32 #c_call, n: s32) -> s32 #foreign;

jai_exported_cb :: (n: s32) -> s32 #c_call #program_export {
    ctx: #Context;
    push_context ctx {
        assert(context.temporary_storage != null);
        p := New(s64);
        defer free(p);
        p.* = cast(s64) n * 10;

        msg := tprint("exported n=% tag=% val=%", n, context.custom_tag, p.*);
        assert(context.temporary_storage.total_occupied > 0);
        log("%", msg);

        buf := talloc(64);
        assert(buf != null);
        reset_temporary_storage();
        assert(context.temporary_storage.total_occupied == 0);
        return cast(s32) (p.* + context.custom_tag);
    }
}

jai_fn_cb :: (n: s32) -> s32 #c_call {
    ctx: #Context;
    ctx.custom_tag = 42;
    push_context ctx {
        s := tprint("fn n=% tag=%", n, context.custom_tag);
        print("%\n", s);
        return n + cast(s32) context.custom_tag;
    }
}

check_at_compile_time :: () -> s64 {
    ctx: #Context;
    push_context ctx {
        assert(context.temporary_storage != null);
        s := tprint("ct=%", context.custom_tag);
        return s.count + context.custom_tag;
    }
}

CT_RES :: #run check_at_compile_time();

main :: () {
    print("ct=%\n", CT_RES);
    r1 := c_call_exported(3);
    r2 := c_call_exported(5);
    r3 := c_call_fn(jai_fn_cb, 8);
    print("results=% % %\n", r1, r2, r3);
}

// C side of c_context.jai: invokes Jai #c_call callbacks that establish a
// default context via `#Context`.
#include <stdint.h>

extern int32_t jai_exported_cb(int32_t n);

int32_t c_call_exported(int32_t n) {
    return jai_exported_cb(n);
}

int32_t c_call_fn(int32_t (*cb)(int32_t), int32_t n) {
    return cb(n);
}

// C side of c_varargs_ptr.jai: variadic functions called through `#c_call`
// procedure pointers and a dispatcher returning `#c_call` function pointers.
#include <stdarg.h>
#include <stdint.h>

typedef int64_t (*var_sum_fn)(int32_t count, ...);
typedef int32_t (*unary_fn)(int32_t);
typedef unary_fn (*getter_fn)(int32_t);

int64_t c_var_sum(int32_t count, ...) {
    va_list ap;
    va_start(ap, count);
    int64_t total = 0;
    for (int32_t i = 0; i < count; ++i) total += va_arg(ap, int32_t);
    va_end(ap);
    return total;
}

var_sum_fn get_var_sum(void) {
    return c_var_sum;
}

static int32_t add_ten(int32_t x) { return x + 10; }
static int32_t mul_three(int32_t x) { return x * 3; }

static unary_fn dispatch_unary(int32_t which) {
    return which == 0 ? add_ten : mul_three;
}

getter_fn get_dispatcher(void) {
    return dispatch_unary;
}

void write_slot(var_sum_fn *slot) {
    *slot = c_var_sum;
}

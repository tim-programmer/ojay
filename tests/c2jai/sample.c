#include "sample.h"
#include <stdarg.h>

struct SampleOpaque {
    int32_t value;
};

static struct SampleOpaque g_opaque_storage;
int32_t sample_global_counter = 100;

SamplePoint sample_add_points(SamplePoint a, SamplePoint b) {
    SamplePoint r = { a.x + b.x, a.y + b.y };
    return r;
}

int32_t sample_inspect_packet(const SamplePacket *pkt) {
    int32_t sum = (int32_t)pkt->tag + (int32_t)pkt->kind + pkt->pt.x + pkt->pt.y;
    sum += (int32_t)pkt->bits_a + (int32_t)pkt->bits_b + (int32_t)pkt->bits_c;
    if (pkt->kind == SAMPLE_INT) {
        sum += pkt->i;
    } else if (pkt->kind == SAMPLE_FLOAT) {
        sum += (int32_t)(pkt->f * 10.0f);
    } else {
        sum += (int32_t)pkt->lo + (int32_t)pkt->hi;
    }
    return sum;
}

int32_t sample_apply(SampleTransformFn fn, SamplePoint pt, int32_t scale) {
    return fn(pt, scale);
}

int64_t sample_sum_var(int32_t count, ...) {
    va_list ap;
    va_start(ap, count);
    int64_t total = 0;
    for (int32_t i = 0; i < count; ++i) total += va_arg(ap, int32_t);
    va_end(ap);
    return total;
}

SampleVarFn sample_get_var_fn(void) {
    return sample_sum_var;
}

SampleOpaque *sample_make_opaque(int32_t v) {
    g_opaque_storage.value = v;
    return &g_opaque_storage;
}

int32_t sample_read_opaque(const SampleOpaque *o) {
    return o ? o->value : -1;
}

void sample_bump_global(int32_t delta) {
    sample_global_counter += delta;
}

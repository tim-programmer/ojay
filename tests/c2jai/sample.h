#ifndef OJAY_C2JAI_SAMPLE_H
#define OJAY_C2JAI_SAMPLE_H

#include <stdint.h>
#include <stdbool.h>

#define SAMPLE_MAGIC    0x1234
#define SAMPLE_NEG      (-7)
#define SAMPLE_FLAG_A   0x01u
#define SAMPLE_FLAG_B   0x04u
#define SAMPLE_FLAGS_AB (SAMPLE_FLAG_A | SAMPLE_FLAG_B)
#define SAMPLE_SCALE    2.5f
#define SAMPLE_GREETING "c2jai-ok"

typedef uint32_t SampleFlags;
typedef struct SampleOpaque SampleOpaque;

typedef enum SampleKind {
    SAMPLE_ERR   = -1,
    SAMPLE_NONE  = 0,
    SAMPLE_INT   = 1,
    SAMPLE_FLOAT = 2,
} SampleKind;

typedef struct SamplePoint {
    int32_t x;
    int32_t y;
} SamplePoint;

typedef struct SamplePacket {
    uint8_t tag;
    SampleKind kind;
    union {
        int32_t i;
        float f;
        struct {
            uint16_t lo;
            uint16_t hi;
        };
    };
    uint32_t bits_a : 4;
    uint32_t bits_b : 12;
    uint32_t bits_c : 16;
    SamplePoint pt;
} SamplePacket;

typedef int32_t (*SampleTransformFn)(SamplePoint pt, int32_t scale);
typedef int64_t (*SampleVarFn)(int32_t count, ...);

extern int32_t sample_global_counter;

SamplePoint sample_add_points(SamplePoint a, SamplePoint b);
int32_t sample_inspect_packet(const SamplePacket *pkt);
int32_t sample_apply(SampleTransformFn fn, SamplePoint pt, int32_t scale);
int64_t sample_sum_var(int32_t count, ...);
SampleVarFn sample_get_var_fn(void);
SampleOpaque *sample_make_opaque(int32_t v);
int32_t sample_read_opaque(const SampleOpaque *o);
void sample_bump_global(int32_t delta);

#endif

#include <stdint.h>
// Counts the characters before the terminating zero.
int64_t c_length(const char *s) {
    int64_t n = 0;
    while (s[n]) n++;
    return n;
}

/* The C side of extern_callback.goose: calls the callback it is handed
   (tools/extern_callbacks.md), as a JIT's code would call a native. */
#include <stdint.h>
typedef int64_t (*each_cb)(void *env, int64_t i, double x);
static inline int64_t each_sum(int64_t n, void *fn, void *env) {
    int64_t sum = 0;
    for (int64_t i = 0; i < n; i++) sum += ((each_cb)fn)(env, i, (double)i * 0.5);
    return sum;
}
typedef void (*tick_cb)(void *env);
static inline void tick(int64_t n, void *fn, void *env) {
    for (int64_t i = 0; i < n; i++) ((tick_cb)fn)(env);
}

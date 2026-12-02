/* The C side of extern_callback_stale.goose: keeps the callback it is handed
   and calls it after its extern call returned, which the thunk refuses. */
#include <stdint.h>
typedef int64_t (*kept_cb)(void *env, int64_t i);
static void *kept_fn, *kept_env;
static inline int64_t keep(int64_t i, void *fn, void *env) {
    kept_fn = fn;
    kept_env = env;
    return ((kept_cb)fn)(env, i);
}
static inline int64_t call_kept(int64_t i) { return ((kept_cb)kept_fn)(kept_env, i); }

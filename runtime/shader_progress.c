// The shader preparation's progress counters (shader_progress.h).
// AC_TEST_PREWARM_MS=<boot ms>[:<library ms>] (a test switch): each step of a boot job, and of the library prebuild,
// sleeps that long, so that a machine with warm caches shows the boot screen and the corner indicator as one with a
// new driver does (docs/building.md "Checks").
#include "shader_progress.h"

#include <stdlib.h>
#include <string.h>

#include "cfg.h"
#include "platform/platform.h"

static struct {
    volatile int32_t on;
    volatile int64_t done, total;
} J[SP_KINDS];

static uint32_t test_ms(int kind) {
    static int32_t ms[2] = {-1, 0};
    if (__atomic_load_n(&ms[0], __ATOMIC_RELAXED) < 0) {
        const char *e = cfg_get("AC_TEST_PREWARM_MS"), *c = e ? strchr(e, ':') : NULL;
        __atomic_store_n(&ms[1], c ? atoi(c + 1) : 0, __ATOMIC_RELAXED);
        __atomic_store_n(&ms[0], e && atoi(e) > 0 ? atoi(e) : 0, __ATOMIC_RELAXED);
    }
    int32_t v = __atomic_load_n(&ms[kind == SP_LIBRARIES], __ATOMIC_RELAXED);
    return v > 0 ? (uint32_t)v : 0;
}

void sp_begin(int kind, uint64_t total) {
    __atomic_store_n(&J[kind].done, 0, __ATOMIC_RELAXED);
    __atomic_store_n(&J[kind].total, (int64_t)total, __ATOMIC_RELAXED);
    __atomic_store_n(&J[kind].on, 1, __ATOMIC_RELEASE);
}

void sp_step(int kind) {
    if (!__atomic_load_n(&J[kind].on, __ATOMIC_RELAXED)) return;
    __atomic_fetch_add(&J[kind].done, 1, __ATOMIC_RELAXED);
    uint32_t ms = test_ms(kind);
    if (ms) plat_sleep_ms(ms);
}

void sp_end(int kind) { __atomic_store_n(&J[kind].on, 0, __ATOMIC_RELEASE); }

int sp_get(int kind, uint64_t *done, uint64_t *total) {
    if (!__atomic_load_n(&J[kind].on, __ATOMIC_ACQUIRE)) return 0;
    int64_t d = __atomic_load_n(&J[kind].done, __ATOMIC_RELAXED), t = __atomic_load_n(&J[kind].total, __ATOMIC_RELAXED);
    *done = (uint64_t)(d > t ? t : d), *total = (uint64_t)t;
    return 1;
}

int sp_boot_active(void) {
    return __atomic_load_n(&J[SP_BOOT_SHADERS].on, __ATOMIC_RELAXED) ||
           __atomic_load_n(&J[SP_BOOT_PIPELINES].on, __ATOMIC_RELAXED);
}

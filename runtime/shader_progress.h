// What the shader and pipeline preparation is doing, for the player: the boot screen and the corner indicator of
// ui/menu.cpp read it (the console window, where these counts were the only sign of life during a long
// preparation, is no longer shown). Three counted jobs, each with a total known when it starts:
//   SP_BOOT_SHADERS    gfx_shader_prewarm: recorded shaders loaded, or translated again under a new translator
//   SP_BOOT_PIPELINES  vk_pipeline_prewarm: the recorded pipelines built before the guest starts (slow with a driver
//                      whose shader cache is empty: after a driver update)
//   SP_LIBRARIES       vk_pipeline.c's stage library prebuild, in the background while the game runs
// The work a draw asked for in play has no total: gfx_shader_async_pending and vk_pipeline_inflight count it.
// Any thread; the counters are atomics and a reader may see a job a step behind.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { SP_BOOT_SHADERS, SP_BOOT_PIPELINES, SP_LIBRARIES, SP_KINDS };

void sp_begin(int kind, uint64_t total);   // the job starts with this many steps
void sp_step(int kind);                    // one more is done; nothing while the job is not running
void sp_end(int kind);
// 1 while the job runs, with its counts; 0 otherwise.
int sp_get(int kind, uint64_t *done, uint64_t *total);
int sp_boot_active(void);                  // either boot job runs

#ifdef __cplusplus
}
#endif

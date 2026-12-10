#ifndef STRATUM_V1_TASK_H_
#define STRATUM_V1_TASK_H_

#include <stdbool.h>
#include <stdint.h>

typedef struct GlobalState GlobalState;

void stratum_v1_task(void *pvParameters);
void stratum_v1_close_connection(GlobalState *GLOBAL_STATE);

// Dual pool mode: starts one stratum V1 connection task per pool (no coordinator, no fallback).
void stratum_v1_dual_start(GlobalState *GLOBAL_STATE);

// Dual pool mode: submits a share to the pool the job came from (job->pool_id).
// Returns false if that pool has no connection (the share is dropped).
struct bm_job;
bool stratum_v1_dual_submit_share(GlobalState *GLOBAL_STATE, const struct bm_job *job,
                                  uint32_t nonce, uint32_t version_bits, uint64_t asic_result_time_us);

#endif // STRATUM_V1_TASK_H_

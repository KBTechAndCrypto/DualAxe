#ifndef DUAL_POOL_H
#define DUAL_POOL_H

#include <stdbool.h>
#include <stdint.h>

#define DUAL_POOL_BALANCE_MIN 1
#define DUAL_POOL_BALANCE_MAX 99
#define DUAL_POOL_BALANCE_DEFAULT 50

typedef enum {
    DUAL_POOL_OK = 0,
    DUAL_POOL_ERR_SAME_POOL,
    DUAL_POOL_ERR_POOL_A_INCOMPLETE,
    DUAL_POOL_ERR_POOL_B_INCOMPLETE,
    DUAL_POOL_ERR_POOL_A_PROTOCOL,
    DUAL_POOL_ERR_POOL_B_PROTOCOL,
    DUAL_POOL_ERR_BALANCE,
} dual_pool_check_t;

// What the dual pool check needs to know about one pool.
typedef struct {
    bool configured; // URL, port and user are set
    bool is_sv2;     // Stratum V2 pool (not supported in dual pool mode)
} dual_pool_slot_cfg_t;

// Checks whether pool A (primary) and pool B (secondary) can be mined simultaneously.
dual_pool_check_t dual_pool_check(uint16_t primary_idx, uint16_t secondary_idx, uint16_t balance,
                                  const dual_pool_slot_cfg_t cfg[2]);

const char *dual_pool_check_message(dual_pool_check_t result);

#endif // DUAL_POOL_H

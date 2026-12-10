#include "dual_pool.h"

dual_pool_check_t dual_pool_check(uint16_t primary_idx, uint16_t secondary_idx, uint16_t balance,
                                  const dual_pool_slot_cfg_t cfg[2])
{
    if (primary_idx == secondary_idx) {
        return DUAL_POOL_ERR_SAME_POOL;
    }
    if (balance < DUAL_POOL_BALANCE_MIN || balance > DUAL_POOL_BALANCE_MAX) {
        return DUAL_POOL_ERR_BALANCE;
    }
    if (!cfg[0].configured) {
        return DUAL_POOL_ERR_POOL_A_INCOMPLETE;
    }
    if (!cfg[1].configured) {
        return DUAL_POOL_ERR_POOL_B_INCOMPLETE;
    }
    if (cfg[0].is_sv2) {
        return DUAL_POOL_ERR_POOL_A_PROTOCOL;
    }
    if (cfg[1].is_sv2) {
        return DUAL_POOL_ERR_POOL_B_PROTOCOL;
    }
    return DUAL_POOL_OK;
}

const char *dual_pool_check_message(dual_pool_check_t result)
{
    switch (result) {
        case DUAL_POOL_OK:                    return "ok";
        case DUAL_POOL_ERR_SAME_POOL:         return "primary and secondary pool must be different";
        case DUAL_POOL_ERR_POOL_A_INCOMPLETE: return "primary pool needs URL, port and user";
        case DUAL_POOL_ERR_POOL_B_INCOMPLETE: return "secondary pool needs URL, port and user";
        case DUAL_POOL_ERR_POOL_A_PROTOCOL:   return "primary pool must use Stratum V1 in dual pool mode";
        case DUAL_POOL_ERR_POOL_B_PROTOCOL:   return "secondary pool must use Stratum V1 in dual pool mode";
        case DUAL_POOL_ERR_BALANCE:           return "poolBalance must be between 1 and 99";
    }
    return "unknown";
}

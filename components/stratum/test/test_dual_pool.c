#include "unity.h"
#include "dual_pool.h"

static const dual_pool_slot_cfg_t OK_CFG[2] = {{.configured = true, .is_sv2 = false},
                                               {.configured = true, .is_sv2 = false}};

TEST_CASE("Dual pool accepts two distinct SV1 pools", "[dual_pool]")
{
    TEST_ASSERT_EQUAL(DUAL_POOL_OK, dual_pool_check(0, 1, 50, OK_CFG));
    TEST_ASSERT_EQUAL(DUAL_POOL_OK, dual_pool_check(3, 7, DUAL_POOL_BALANCE_MIN, OK_CFG));
    TEST_ASSERT_EQUAL(DUAL_POOL_OK, dual_pool_check(3, 7, DUAL_POOL_BALANCE_MAX, OK_CFG));
}

TEST_CASE("Dual pool rejects identical pool indices", "[dual_pool]")
{
    TEST_ASSERT_EQUAL(DUAL_POOL_ERR_SAME_POOL, dual_pool_check(2, 2, 50, OK_CFG));
}

TEST_CASE("Dual pool rejects out of range balance", "[dual_pool]")
{
    TEST_ASSERT_EQUAL(DUAL_POOL_ERR_BALANCE, dual_pool_check(0, 1, 0, OK_CFG));
    TEST_ASSERT_EQUAL(DUAL_POOL_ERR_BALANCE, dual_pool_check(0, 1, 100, OK_CFG));
}

TEST_CASE("Dual pool rejects unconfigured pools", "[dual_pool]")
{
    dual_pool_slot_cfg_t cfg[2] = {OK_CFG[0], OK_CFG[1]};

    cfg[0].configured = false;
    TEST_ASSERT_EQUAL(DUAL_POOL_ERR_POOL_A_INCOMPLETE, dual_pool_check(0, 1, 50, cfg));

    cfg[0].configured = true;
    cfg[1].configured = false;
    TEST_ASSERT_EQUAL(DUAL_POOL_ERR_POOL_B_INCOMPLETE, dual_pool_check(0, 1, 50, cfg));
}

TEST_CASE("Dual pool rejects Stratum V2 pools", "[dual_pool]")
{
    dual_pool_slot_cfg_t cfg[2] = {OK_CFG[0], OK_CFG[1]};

    cfg[1].is_sv2 = true;
    TEST_ASSERT_EQUAL(DUAL_POOL_ERR_POOL_B_PROTOCOL, dual_pool_check(0, 1, 50, cfg));

    cfg[0].is_sv2 = true;
    TEST_ASSERT_EQUAL(DUAL_POOL_ERR_POOL_A_PROTOCOL, dual_pool_check(0, 1, 50, cfg));
}

TEST_CASE("Dual pool messages are defined for every result", "[dual_pool]")
{
    for (int r = DUAL_POOL_OK; r <= DUAL_POOL_ERR_BALANCE; r++) {
        TEST_ASSERT_NOT_NULL(dual_pool_check_message((dual_pool_check_t)r));
        TEST_ASSERT_TRUE(dual_pool_check_message((dual_pool_check_t)r)[0] != '\0');
    }
}

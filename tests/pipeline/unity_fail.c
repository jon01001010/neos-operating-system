/* tests/pipeline/unity_fail.c (pipeline part 8, run by cjson.sh): Unity as
 * shipped, with setjmp: a failing assertion longjmps out of its test
 * (TEST_ABORT), from as deep as it is, and the next test runs. Tests that
 * fail ON PURPOSE, so the jump is taken; printed lines compared with the
 * same C built natively (glibc's setjmp). */
#include <stdio.h>
#include "tests/unity/examples/unity_config.h"
#include "tests/unity/src/unity.h"

static int ran_after;            /* lines after a failing assert that ran */
static int depth_seen;

void setUp(void) {}
void tearDown(void) {}

static void check_deep(int n, int want)
{
    depth_seen = n;
    if (n == 0) { TEST_ASSERT_EQUAL_INT(want, 41); ran_after++; return; }
    check_deep(n - 1, want);
    ran_after++;                  /* skipped by the jump */
}

static void passes(void) { TEST_ASSERT_EQUAL_INT(4, 2 + 2); }
static void fails_here(void) { TEST_ASSERT_EQUAL_INT(5, 2 + 2); ran_after++; }
static void fails_deep(void) { check_deep(12, 42); ran_after++; }
static void fails_message(void) { TEST_FAIL_MESSAGE("on purpose"); ran_after++; }
static void ignored(void) { TEST_IGNORE_MESSAGE("not today"); ran_after++; }
static void passes_after(void) { TEST_ASSERT_EQUAL_STRING("abc", "abc"); TEST_ASSERT_EQUAL_INT(13, depth_seen + 13); }
static void deep_passes(void) { check_deep(5, 41); }
static void reports(void)
{
    printf("lines after a failing assertion that ran: %d\n", ran_after);
    TEST_ASSERT_EQUAL_INT(6, ran_after);
}

int main(void)
{
    UNITY_BEGIN();
    RUN_TEST(passes);
    RUN_TEST(fails_here);
    RUN_TEST(fails_deep);
    RUN_TEST(fails_message);
    RUN_TEST(ignored);
    RUN_TEST(passes_after);
    RUN_TEST(deep_passes);
    RUN_TEST(reports);
    return UNITY_END();
}

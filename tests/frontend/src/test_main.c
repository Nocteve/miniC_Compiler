#include "test_framework.h"

int g_test_failures = 0;
int g_test_checks = 0;
TestEntry g_tests[TEST_MAX];
int g_test_count = 0;
const char *g_current_test = NULL;

int main(void) {
    return test_run_all();
}

int test_run_all(void) {
    int i;
    printf("running %d frontend tests\n", g_test_count);
    for (i = 0; i < g_test_count; i++) {
        int before = g_test_failures;
        g_current_test = g_tests[i].name;
        g_tests[i].fn();
        if (g_test_failures == before) {
            printf("  ok   %s\n", g_tests[i].name);
        } else {
            printf("  FAIL %s\n", g_tests[i].name);
        }
    }
    printf("%d checks, %d failures\n", g_test_checks, g_test_failures);
    return g_test_failures == 0 ? 0 : 1;
}

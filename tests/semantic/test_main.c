#include "test_framework.h"

int g_test_failures = 0;
int g_test_checks = 0;

void suite_common(void);
void suite_diagnostic(void);
void suite_json(void);
void suite_symbol(void);
void suite_semantic(void);

int main(void)
{
    suite_common();
    suite_diagnostic();
    suite_json();
    suite_symbol();
    suite_semantic();

    printf("----------------------------------------\n");
    printf("共 %d 项检查，失败 %d 项\n", g_test_checks, g_test_failures);
    if (g_test_failures == 0) {
        printf("全部测试通过\n");
        return 0;
    }
    return 1;
}

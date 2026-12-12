/* 轻量测试入口：项目内单元测试不引入外部 C 测试框架（测试方案 2.1 节）。 */
#ifndef TEST_FRAMEWORK_H
#define TEST_FRAMEWORK_H

#include <stdio.h>
#include <string.h>

extern int g_test_failures;
extern int g_test_checks;

#define CHECK(cond)                                                        \
    do {                                                                   \
        ++g_test_checks;                                                   \
        if (!(cond)) {                                                     \
            ++g_test_failures;                                             \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);         \
        }                                                                  \
    } while (0)

#define CHECK_STREQ(expected, actual)                                      \
    do {                                                                   \
        ++g_test_checks;                                                   \
        if (strcmp((expected), (actual)) != 0) {                           \
            ++g_test_failures;                                             \
            printf("FAIL %s:%d: 字符串不相等\n  期望: %s\n  实际: %s\n", \
                   __FILE__, __LINE__, (expected), (actual));              \
        }                                                                  \
    } while (0)

/* 检查 haystack 中是否包含子串 needle（用于 JSON 输出断言） */
#define CHECK_CONTAINS(haystack, needle)                                   \
    do {                                                                   \
        ++g_test_checks;                                                   \
        if (strstr((haystack), (needle)) == NULL) {                        \
            ++g_test_failures;                                             \
            printf("FAIL %s:%d: 未找到子串: %s\n  全文: %s\n",             \
                   __FILE__, __LINE__, (needle), (haystack));              \
        }                                                                  \
    } while (0)

#endif /* TEST_FRAMEWORK_H */

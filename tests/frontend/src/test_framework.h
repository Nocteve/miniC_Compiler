#ifndef FRONTEND_TEST_FRAMEWORK_H
#define FRONTEND_TEST_FRAMEWORK_H

/*
 * 轻量测试框架：不使用外部 C 测试框架，符合《测试与验收方案》
 * 第 2.1 节“项目内轻量测试入口”的要求。
 *
 * 用法：
 *   static void test_xxx(void) { CHECK(cond); ... }
 *   REGISTER_TEST(test_xxx);
 *  main 中调用 test_run_all()。
 */

#include <stdio.h>
#include <string.h>

typedef void (*TestFn)(void);

typedef struct {
    const char *name;
    TestFn fn;
} TestEntry;

#define TEST_MAX 256

extern int g_test_failures;
extern int g_test_checks;
extern TestEntry g_tests[TEST_MAX];
extern int g_test_count;
extern const char *g_current_test;

#ifdef _MSC_VER
#pragma section(".CRT$XCU", read)
#define REGISTER_TEST(test_fn)                                               \
    static void register_##test_fn(void) {                                   \
        if (g_test_count < TEST_MAX) {                                       \
            g_tests[g_test_count].name = #test_fn;                           \
            g_tests[g_test_count].fn = test_fn;                              \
            g_test_count++;                                                  \
        }                                                                    \
    }                                                                        \
    __declspec(allocate(".CRT$XCU"))                                         \
    static void (__cdecl * const register_##test_fn##_entry)(void) =          \
        register_##test_fn;
#else
#define REGISTER_TEST(test_fn)                                               \
    static void register_##test_fn(void) __attribute__((constructor));       \
    static void register_##test_fn(void) {                                   \
        if (g_test_count < TEST_MAX) {                                       \
            g_tests[g_test_count].name = #test_fn;                           \
            g_tests[g_test_count].fn = test_fn;                              \
            g_test_count++;                                                  \
        }                                                                    \
    }
#endif

#define CHECK(cond)                                                          \
    do {                                                                     \
        g_test_checks++;                                                     \
        if (!(cond)) {                                                       \
            g_test_failures++;                                               \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);\
        }                                                                    \
    } while (0)

#define CHECK_STREQ(a, b)                                                    \
    do {                                                                     \
        g_test_checks++;                                                     \
        if (strcmp((a), (b)) != 0) {                                         \
            g_test_failures++;                                               \
            fprintf(stderr, "  FAIL %s:%d: \"%s\" != \"%s\"\n",              \
                    __FILE__, __LINE__, (a), (b));                           \
        }                                                                    \
    } while (0)

#define CHECK_SPAN(span_, line_, col_, off_, len_)                           \
    do {                                                                     \
        CHECK((span_).line == (uint32_t)(line_));                            \
        CHECK((span_).column == (uint32_t)(col_));                           \
        CHECK((span_).offset == (uint32_t)(off_));                           \
        CHECK((span_).length == (uint32_t)(len_));                           \
    } while (0)

int test_run_all(void);

#endif /* FRONTEND_TEST_FRAMEWORK_H */

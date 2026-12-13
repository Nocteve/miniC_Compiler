/* 公共基础设施测试：内存区、字符串、动态数组。 */
#include "minic/common.h"
#include "test_framework.h"

#include <string.h>

/* 由本测试文件生成一份动态数组实现（宏要求在一个 .c 中实例化） */
MINIC_DARRAY_DECL(IntArray, int);
MINIC_DARRAY_IMPL(IntArray, int)

static void test_compilation_source(void)
{
    Compilation *c = compilation_create("hello.mc", "int main() { }");
    const SourceFile *source;

    CHECK(c != NULL);
    source = compilation_source(c);
    CHECK(source != NULL);
    CHECK_STREQ("hello.mc", source->file_name);
    CHECK_STREQ("int main() { }", source->text);
    CHECK(source->length == strlen("int main() { }"));
    compilation_destroy(c);
}

static void test_source_copied(void)
{
    char buffer[] = "int a;";
    Compilation *c = compilation_create("copy.mc", buffer);
    const SourceFile *source;

    CHECK(c != NULL);
    buffer[0] = 'X'; /* 源文本必须被复制，不受调用方缓冲区影响 */
    source = compilation_source(c);
    CHECK(source->text[0] == 'i');
    compilation_destroy(c);
}

static void test_alloc_zeroed_and_aligned(void)
{
    Compilation *c = compilation_create("alloc.mc", "x");
    int i;

    CHECK(c != NULL);
    for (i = 0; i < 100; ++i) {
        unsigned char *p = (unsigned char *)compilation_alloc(c, 37);
        size_t j;
        CHECK(p != NULL);
        for (j = 0; j < 37; ++j) {
            if (p[j] != 0) {
                CHECK(0); /* 内存区分配必须清零 */
                break;
            }
        }
        CHECK(((uintptr_t)p & 0xF) == 0); /* 16 字节对齐 */
    }
    compilation_destroy(c);
}

static void test_strdup_strndup(void)
{
    Compilation *c = compilation_create("str.mc", "x");
    char *copy = compilation_strdup(c, "变量 value");
    char *truncated = compilation_strndup(c, "abcdef", 3);

    CHECK(copy != NULL && strcmp(copy, "变量 value") == 0);
    CHECK(truncated != NULL && strcmp(truncated, "abc") == 0);
    compilation_destroy(c);
}

static void test_sprintf(void)
{
    Compilation *c = compilation_create("sprintf.mc", "x");
    char *text = compilation_sprintf(c, "%s %d %s", "v", 42, "end");

    CHECK(text != NULL && strcmp(text, "v 42 end") == 0);
    compilation_destroy(c);
}

static void test_dynamic_array_growth(void)
{
    Compilation *c = compilation_create("array.mc", "x");
    IntArray array = {NULL, 0, 0};
    int i;

    for (i = 0; i < 1000; ++i) {
        CHECK(IntArray_push(&array, c, i * 7));
    }
    CHECK(array.length == 1000);
    for (i = 0; i < 1000; ++i) {
        CHECK(array.data[i] == i * 7);
    }
    compilation_destroy(c);
}

static void test_large_allocation_includes_alignment_padding(void)
{
    Compilation *c = compilation_create("large.mc", "x");
    unsigned char *p = (unsigned char *)compilation_alloc(c, 100000);
    size_t i;

    CHECK(p != NULL);
    for (i = 0; i < 100000; ++i) {
        p[i] = (unsigned char)(i & 0xFF);
    }
    CHECK(p[0] == 0 && p[99999] == 159);
    compilation_destroy(c);
}

void suite_common(void)
{
    test_compilation_source();
    test_source_copied();
    test_alloc_zeroed_and_aligned();
    test_strdup_strndup();
    test_sprintf();
    test_dynamic_array_growth();
    test_large_allocation_includes_alignment_padding();
}

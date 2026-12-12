/* 诊断模块测试：收集多条诊断、阶段名、errors.json 输出。 */
#include "minic/diagnostic.h"
#include "minic/json.h"
#include "test_framework.h"

static SourceSpan sp(uint32_t line, uint32_t column, uint32_t offset, uint32_t length)
{
    SourceSpan span = {"json_err.mc", line, column, offset, length};
    return span;
}

static void test_stage_names(void)
{
    CHECK_STREQ("lexer", diag_stage_name(DIAG_LEXER));
    CHECK_STREQ("parser", diag_stage_name(DIAG_PARSER));
    CHECK_STREQ("semantic", diag_stage_name(DIAG_SEMANTIC));
    CHECK_STREQ("ir", diag_stage_name(DIAG_IR));
    CHECK_STREQ("target", diag_stage_name(DIAG_TARGET));
    CHECK_STREQ("runtime", diag_stage_name(DIAG_RUNTIME));
    CHECK_STREQ("io", diag_stage_name(DIAG_IO));
    CHECK_STREQ("internal", diag_stage_name(DIAG_INTERNAL));
}

static void test_collect_multiple(void)
{
    Compilation *c = compilation_create("multi.mc", "x");
    DiagnosticList list;

    diag_list_init(&list, c);
    CHECK(diag_count(&list) == 0);
    CHECK(diag_report(&list, DIAG_SEMANTIC, sp(3, 5, 20, 1), "变量 a 未声明"));
    CHECK(diag_report(&list, DIAG_SEMANTIC, sp(4, 9, 30, 3), "变量 %s 重复声明", "abc"));
    CHECK(diag_count(&list) == 2);

    CHECK(list.data[0].stage == DIAG_SEMANTIC);
    CHECK(list.data[0].span.line == 3);
    CHECK(list.data[0].span.column == 5);
    CHECK(list.data[0].span.offset == 20);
    CHECK(list.data[0].span.length == 1);
    CHECK_STREQ("变量 a 未声明", list.data[0].message);

    CHECK(list.data[1].span.line == 4);
    CHECK_STREQ("变量 abc 重复声明", list.data[1].message);
    compilation_destroy(c);
}

static void test_write_json(void)
{
    Compilation *c = compilation_create("json_err.mc", "x");
    DiagnosticList list;
    JsonBuffer buffer;

    diag_list_init(&list, c);
    diag_report(&list, DIAG_SEMANTIC, sp(8, 12, 96, 5), "变量 value 未声明");
    json_buffer_init(&buffer, c);
    CHECK(diag_write_json(&list, &buffer));
    CHECK_STREQ(
        "{\"status\":\"failed\",\"errors\":[{\"stage\":\"semantic\","
        "\"message\":\"变量 value 未声明\",\"span\":{\"file\":\"json_err.mc\","
        "\"line\":8,\"column\":12,\"offset\":96,\"length\":5}}]}",
        json_buffer_data(&buffer));
    compilation_destroy(c);
}

static void test_write_json_empty(void)
{
    Compilation *c = compilation_create("json_ok.mc", "x");
    DiagnosticList list;
    JsonBuffer buffer;

    diag_list_init(&list, c);
    json_buffer_init(&buffer, c);
    CHECK(diag_write_json(&list, &buffer));
    CHECK_STREQ("{\"status\":\"ok\",\"errors\":[]}", json_buffer_data(&buffer));
    compilation_destroy(c);
}

void suite_diagnostic(void)
{
    test_stage_names();
    test_collect_multiple();
    test_write_json();
    test_write_json_empty();
}

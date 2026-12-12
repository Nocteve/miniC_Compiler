/* JSON 输出基础测试：转义、容器嵌套、逗号维护、源位置。 */
#include "minic/json.h"
#include "test_framework.h"

static void test_scalars_and_nesting(void)
{
    Compilation *c = compilation_create("json.mc", "x");
    JsonBuffer b;

    json_buffer_init(&b, c);
    CHECK(json_begin_object(&b));
    CHECK(json_key(&b, "name"));
    CHECK(json_string_value(&b, "minicc"));
    CHECK(json_key(&b, "values"));
    CHECK(json_begin_array(&b));
    CHECK(json_int_value(&b, -42));
    CHECK(json_uint_value(&b, 2147483647ULL));
    CHECK(json_bool_value(&b, true));
    CHECK(json_bool_value(&b, false));
    CHECK(json_null_value(&b));
    CHECK(json_end_array(&b));
    CHECK(json_key(&b, "empty_obj"));
    CHECK(json_begin_object(&b));
    CHECK(json_end_object(&b));
    CHECK(json_key(&b, "empty_arr"));
    CHECK(json_begin_array(&b));
    CHECK(json_end_array(&b));
    CHECK(json_end_object(&b));

    CHECK_STREQ(
        "{\"name\":\"minicc\",\"values\":[-42,2147483647,true,false,null],"
        "\"empty_obj\":{},\"empty_arr\":[]}",
        json_buffer_data(&b));
    CHECK(json_buffer_length(&b) == strlen(json_buffer_data(&b)));
    compilation_destroy(c);
}

static void test_string_escapes(void)
{
    Compilation *c = compilation_create("esc.mc", "x");
    JsonBuffer b;

    json_buffer_init(&b, c);
    CHECK(json_begin_array(&b));
    CHECK(json_string_value(&b, "引号\"反斜杠\\换行\n回车\r制表\t"));
    CHECK(json_string_value(&b, "退格\b换页\f控制\x01\x1f结束"));
    CHECK(json_string_value(&b, "UTF-8 变量值 \xE4\xB8\xAD\xE6\x96\x87"));
    CHECK(json_end_array(&b));

    CHECK_STREQ(
        "[\"引号\\\"反斜杠\\\\换行\\n回车\\r制表\\t\","
        "\"退格\\b换页\\f控制\\u0001\\u001f结束\","
        "\"UTF-8 变量值 中文\"]",
        json_buffer_data(&b));
    compilation_destroy(c);
}

static void test_raw_value_and_key_escape(void)
{
    Compilation *c = compilation_create("raw.mc", "x");
    JsonBuffer b;

    json_buffer_init(&b, c);
    CHECK(json_begin_object(&b));
    CHECK(json_key(&b, "a\"b"));
    CHECK(json_raw_value(&b, "{\"nested\":true}"));
    CHECK(json_end_object(&b));

    CHECK_STREQ("{\"a\\\"b\":{\"nested\":true}}", json_buffer_data(&b));
    compilation_destroy(c);
}

static void test_span_value(void)
{
    Compilation *c = compilation_create("span.mc", "x");
    JsonBuffer b;
    SourceSpan span = {"span.mc", 3, 5, 20, 1};

    json_buffer_init(&b, c);
    CHECK(json_span_value(&b, &span));
    CHECK_STREQ(
        "{\"file\":\"span.mc\",\"line\":3,\"column\":5,\"offset\":20,\"length\":1}",
        json_buffer_data(&b));

    /* 无文件名的位置不输出 file 字段 */
    json_buffer_init(&b, c);
    span.file = NULL;
    CHECK(json_span_value(&b, &span));
    CHECK_STREQ("{\"line\":3,\"column\":5,\"offset\":20,\"length\":1}",
                json_buffer_data(&b));

    /* NULL 位置输出 null */
    json_buffer_init(&b, c);
    CHECK(json_span_value(&b, NULL));
    CHECK_STREQ("null", json_buffer_data(&b));
    compilation_destroy(c);
}

static void test_mismatched_end_fails(void)
{
    Compilation *c = compilation_create("mismatch.mc", "x");
    JsonBuffer b;

    json_buffer_init(&b, c);
    CHECK(json_begin_object(&b));
    CHECK(!json_end_array(&b)); /* begin/end 不配对必须失败且不弹栈 */
    CHECK(json_end_object(&b)); /* 对象仍在栈上，可以正常关闭 */
    compilation_destroy(c);
}

static void test_key_outside_object_fails(void)
{
    Compilation *c = compilation_create("key.mc", "x");
    JsonBuffer b;

    json_buffer_init(&b, c);
    CHECK(json_begin_array(&b));
    CHECK(!json_key(&b, "not_allowed"));
    CHECK(json_end_array(&b));
    compilation_destroy(c);
}

void suite_json(void)
{
    test_scalars_and_nesting();
    test_string_escapes();
    test_raw_value_and_key_escape();
    test_span_value();
    test_mismatched_end_fails();
    test_key_outside_object_fails();
}

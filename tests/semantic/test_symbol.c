/* 符号表与作用域树测试：声明、查找、遮蔽、重复声明、main_outer、JSON。 */
#include "minic/symbol.h"
#include "test_framework.h"

static SourceSpan sp(uint32_t line, uint32_t column)
{
    SourceSpan span = {"sym_json.mc", line, column, 0, 1};
    return span;
}

static void test_type_names(void)
{
    CHECK_STREQ("int", minic_type_name(MINIC_TYPE_INT));
    CHECK_STREQ("bool", minic_type_name(MINIC_TYPE_BOOL));
    CHECK_STREQ("invalid", minic_type_name(MINIC_TYPE_INVALID));
}

static void test_declare_and_lookup(void)
{
    Compilation *c = compilation_create("t.mc", "x");
    SymbolTable *table = symbol_table_create(c);
    ScopeId root = symbol_add_scope(table, c, 0);
    ScopeId inner = symbol_add_scope(table, c, root);
    SymbolId a = 0, b = 0;

    CHECK(root == 1);
    CHECK(inner == 2);
    CHECK(scope_count(table) == 2);

    CHECK(symbol_declare(table, c, root, "a", MINIC_TYPE_INT, sp(1, 5), true, &a) ==
          SYMBOL_DECLARE_OK);
    CHECK(symbol_declare(table, c, inner, "b", MINIC_TYPE_BOOL, sp(2, 9), false, &b) ==
          SYMBOL_DECLARE_OK);
    CHECK(a == 1 && b == 2);
    CHECK(symbol_count(table) == 2);

    /* 从内部作用域查找：先命中本层，再向外层 */
    CHECK(symbol_lookup(table, inner, "a") == a);
    CHECK(symbol_lookup(table, inner, "b") == b);
    CHECK(symbol_lookup(table, root, "b") == 0); /* 内层声明对外层不可见 */

    const Symbol *symbol = symbol_get(table, a);
    CHECK(symbol != NULL);
    CHECK_STREQ("v1", symbol->ir_name);
    CHECK_STREQ("a", symbol->name);
    CHECK(symbol->type == MINIC_TYPE_INT);
    CHECK(symbol->scope_id == root);
    CHECK(symbol->main_outer);
    CHECK(symbol->declaration_span.line == 1);

    const Symbol *inner_symbol = symbol_get(table, b);
    CHECK(!inner_symbol->main_outer);
    CHECK_STREQ("v2", inner_symbol->ir_name);

    const Scope *scope2 = scope_get(table, inner);
    CHECK(scope2->parent == root);
    CHECK(scope2->local_count == 1);
    compilation_destroy(c);
}

static void test_shadowing(void)
{
    Compilation *c = compilation_create("shadow.mc", "x");
    SymbolTable *table = symbol_table_create(c);
    ScopeId root = symbol_add_scope(table, c, 0);
    ScopeId inner = symbol_add_scope(table, c, root);
    SymbolId outer_a = 0, inner_a = 0;

    CHECK(symbol_declare(table, c, root, "a", MINIC_TYPE_INT, sp(1, 5), true,
                         &outer_a) == SYMBOL_DECLARE_OK);
    CHECK(symbol_declare(table, c, inner, "a", MINIC_TYPE_BOOL, sp(3, 9), false,
                         &inner_a) == SYMBOL_DECLARE_OK);
    CHECK(outer_a != inner_a);

    /* 内层遮蔽外层：从内层查找命中内层声明 */
    CHECK(symbol_lookup(table, inner, "a") == inner_a);
    CHECK(symbol_lookup(table, root, "a") == outer_a);
    CHECK(symbol_get(table, inner_a)->type == MINIC_TYPE_BOOL);
    compilation_destroy(c);
}

static void test_duplicate_in_same_scope(void)
{
    Compilation *c = compilation_create("dup.mc", "x");
    SymbolTable *table = symbol_table_create(c);
    ScopeId root = symbol_add_scope(table, c, 0);
    ScopeId inner = symbol_add_scope(table, c, root);
    SymbolId first = 0, dup = 99, shadow = 0;

    CHECK(symbol_declare(table, c, root, "a", MINIC_TYPE_INT, sp(1, 5), true,
                         &first) == SYMBOL_DECLARE_OK);
    /* 同作用域重复：返回 DUPLICATE，out_id 置 0，不新增符号 */
    CHECK(symbol_declare(table, c, root, "a", MINIC_TYPE_INT, sp(2, 5), true,
                         &dup) == SYMBOL_DECLARE_DUPLICATE);
    CHECK(dup == 0);
    CHECK(symbol_count(table) == 1);
    /* 内层同名不视为重复（遮蔽） */
    CHECK(symbol_declare(table, c, inner, "a", MINIC_TYPE_INT, sp(3, 5), false,
                         &shadow) == SYMBOL_DECLARE_OK);
    CHECK(symbol_count(table) == 2);
    compilation_destroy(c);
}

static void test_write_json(void)
{
    Compilation *c = compilation_create("sym_json.mc", "x");
    SymbolTable *table = symbol_table_create(c);
    ScopeId root = symbol_add_scope(table, c, 0);
    ScopeId inner = symbol_add_scope(table, c, root);
    SymbolId a = 0, b = 0;
    JsonBuffer buffer;

    symbol_declare(table, c, root, "a", MINIC_TYPE_INT, sp(3, 5), true, &a);
    symbol_declare(table, c, inner, "b", MINIC_TYPE_BOOL, sp(4, 9), false, &b);
    json_buffer_init(&buffer, c);
    CHECK(symbol_table_write_json(table, &buffer));
    CHECK_STREQ(
        "{\"symbols\":[{\"symbol_id\":1,\"ir_name\":\"v1\",\"name\":\"a\","
        "\"type\":\"int\",\"scope_id\":1,\"main_outer\":true,"
        "\"declaration_span\":{\"file\":\"sym_json.mc\",\"line\":3,\"column\":5,"
        "\"offset\":0,\"length\":1}},"
        "{\"symbol_id\":2,\"ir_name\":\"v2\",\"name\":\"b\",\"type\":\"bool\","
        "\"scope_id\":2,\"main_outer\":false,\"declaration_span\":{\"file\":"
        "\"sym_json.mc\",\"line\":4,\"column\":9,\"offset\":0,\"length\":1}}],"
        "\"scopes\":[{\"scope_id\":1,\"parent\":null},"
        "{\"scope_id\":2,\"parent\":1}]}",
        json_buffer_data(&buffer));
    compilation_destroy(c);
}

void suite_symbol(void)
{
    test_type_names();
    test_declare_and_lookup();
    test_shadowing();
    test_duplicate_in_same_scope();
    test_write_json();
}

#include "test_framework.h"
#include "test_util.h"

#include <string.h>

/* ------------------------------------------------------------------ */
/* 语法分析单元测试：覆盖各语句、优先级、结合性、括号、悬空 else、缺分号、  */
/* 括号不匹配和不支持的语法形式（测试方案 2.1 节语法行）。                */
/* ------------------------------------------------------------------ */

#define SPAN_OK(span_, line_, col_, off_, len_)                             \
    do {                                                                    \
        CHECK((span_).file != NULL);                                        \
        CHECK_STREQ((span_).file, "test.mc");                               \
        CHECK_SPAN(span_, line_, col_, off_, len_);                         \
    } while (0)

static void test_minimal_program(void) {
    ParseResult r = parse_string("int main(){}");
    CHECK(r.parse_ok);
    CHECK(r.program != NULL);
    CHECK(r.program->base.kind == AST_PROGRAM);
    CHECK(r.program->base.id == 1);
    SPAN_OK(r.program->base.span, 1, 1, 0, 12);
    CHECK(r.program->body != NULL);
    CHECK(r.program->body->base.kind == AST_BLOCK);
    CHECK(r.program->body->count == 0);
    parse_result_free(&r);
}

static void test_spec_example_full_program(void) {
    const char *src =
        "int main()\n"
        "{\n"
        "    int a = 3;\n"
        "    int b = 4;\n"
        "    int c;\n"
        "    bool same;\n"
        "\n"
        "    c = a * b + 2;\n"
        "    same = c == 14;\n"
        "\n"
        "    {\n"
        "        int c = 1;\n"
        "        a = a + c;\n"
        "    }\n"
        "\n"
        "    if (same) {\n"
        "        b = b + 1;\n"
        "    } else {\n"
        "        b = 0;\n"
        "    }\n"
        "}\n";
    ParseResult r = parse_string(src);
    AstBlock *body;
    CHECK(r.parse_ok);
    body = r.program->body;
    CHECK(body->count == 8);
    CHECK(body->items[0]->kind == AST_DECLARATION);
    CHECK(body->items[1]->kind == AST_DECLARATION);
    CHECK(body->items[2]->kind == AST_DECLARATION);
    CHECK(body->items[3]->kind == AST_DECLARATION);
    CHECK(body->items[4]->kind == AST_ASSIGN);
    CHECK(body->items[5]->kind == AST_ASSIGN);
    CHECK(body->items[6]->kind == AST_BLOCK);
    CHECK(body->items[7]->kind == AST_IF);
    /* 未初始化声明的 init 为 NULL */
    CHECK(((AstDeclaration *)body->items[2])->init == NULL);
    CHECK(((AstDeclaration *)body->items[3])->init == NULL);
    parse_result_free(&r);
}

/* 规格 4.4 节优先级示例：
 * a + b * 2 < 10 && !flag || done
 * == (((a + (b * 2)) < 10) && (!flag)) || done */
static void test_spec_examples_logic_and_while(void) {
    /* 规格 9.2 示例：逻辑运算与短路求值 */
    const char *src2 =
        "int main()\n"
        "{\n"
        "    int a = 0;\n"
        "    int b = 10;\n"
        "    bool flag = false;\n"
        "\n"
        "    if (a != 0 && b / a > 1) {\n"
        "        b = 0;\n"
        "    } else {\n"
        "        b = b + 1;\n"
        "    }\n"
        "\n"
        "    flag = a == 0 || b / a > 1;\n"
        "}\n";
    /* 规格 9.3 示例：while 循环 */
    const char *src3 =
        "int main()\n"
        "{\n"
        "    int n = 5;\n"
        "    int sum = 0;\n"
        "    bool running = true;\n"
        "\n"
        "    while (running && n > 0) {\n"
        "        sum = sum + n;\n"
        "        n = n - 1;\n"
        "\n"
        "        if (n == 0) {\n"
        "            running = false;\n"
        "        } else {\n"
        "            running = true;\n"
        "        }\n"
        "    }\n"
        "}\n";
    ParseResult r2 = parse_string(src2);
    ParseResult r3 = parse_string(src3);
    AstIf *if2;
    AstBinary *and_expr;
    CHECK(r2.parse_ok);
    if2 = (AstIf *)r2.program->body->items[3];
    CHECK(if2->base.kind == AST_IF);
    and_expr = (AstBinary *)if2->cond;   /* a != 0 && b / a > 1 */
    CHECK(and_expr->base.kind == AST_BINARY && and_expr->op == AST_BIN_AND);
    CHECK(r3.parse_ok);
    CHECK(r3.program->body->items[3]->kind == AST_WHILE);
    parse_result_free(&r2);
    parse_result_free(&r3);
}

static void test_precedence_layers(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    int a; int b; bool flag; bool done;\n"
        "    a = a + b * 2 < 10 && !flag || done;\n"
        "}\n");
    AstAssign *assign;
    AstBinary *or_node, *and_node, *lt_node, *add_node, *mul_node;
    AstUnary *not_node;
    CHECK(r.parse_ok);
    assign = (AstAssign *)r.program->body->items[4];
    CHECK(assign->base.kind == AST_ASSIGN);

    or_node = (AstBinary *)assign->value;
    CHECK(or_node->base.kind == AST_BINARY && or_node->op == AST_BIN_OR);

    and_node = (AstBinary *)or_node->lhs;
    CHECK(and_node->base.kind == AST_BINARY && and_node->op == AST_BIN_AND);

    lt_node = (AstBinary *)and_node->lhs;
    CHECK(lt_node->base.kind == AST_BINARY && lt_node->op == AST_BIN_LT);

    not_node = (AstUnary *)and_node->rhs;
    CHECK(not_node->base.kind == AST_UNARY && not_node->op == AST_UNARY_NOT);

    add_node = (AstBinary *)lt_node->lhs;
    CHECK(add_node->base.kind == AST_BINARY && add_node->op == AST_BIN_ADD);

    mul_node = (AstBinary *)add_node->rhs;
    CHECK(mul_node->base.kind == AST_BINARY && mul_node->op == AST_BIN_MUL);

    /* 叶子 */
    CHECK(add_node->lhs->kind == AST_IDENTIFIER);
    CHECK(mul_node->lhs->kind == AST_IDENTIFIER);
    CHECK(mul_node->rhs->kind == AST_INT_LITERAL);
    CHECK(lt_node->rhs->kind == AST_INT_LITERAL);
    CHECK(not_node->operand->kind == AST_IDENTIFIER);
    CHECK(or_node->rhs->kind == AST_IDENTIFIER);
    parse_result_free(&r);
}

static void test_left_associativity(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    int a; int b; int c;\n"
        "    a = a - b - c;\n"
        "    b = 1 - 2 + 3;\n"
        "    c = a / b / 2;\n"
        "}\n");
    AstAssign *s1, *s2, *s3;
    AstBinary *outer, *inner;
    CHECK(r.parse_ok);
    s1 = (AstAssign *)r.program->body->items[3];
    s2 = (AstAssign *)r.program->body->items[4];
    s3 = (AstAssign *)r.program->body->items[5];

    outer = (AstBinary *)s1->value;           /* (a - b) - c */
    CHECK(outer->op == AST_BIN_SUB);
    inner = (AstBinary *)outer->lhs;
    CHECK(inner->op == AST_BIN_SUB);
    CHECK(inner->lhs->kind == AST_IDENTIFIER);

    outer = (AstBinary *)s2->value;           /* (1 - 2) + 3 */
    CHECK(outer->op == AST_BIN_ADD);
    CHECK(((AstBinary *)outer->lhs)->op == AST_BIN_SUB);

    outer = (AstBinary *)s3->value;           /* (a / b) / 2 */
    CHECK(outer->op == AST_BIN_DIV);
    CHECK(((AstBinary *)outer->lhs)->op == AST_BIN_DIV);
    parse_result_free(&r);
}

static void test_unary_right_associativity(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    bool flag; int a;\n"
        "    flag = !!flag;\n"
        "    a = -a;\n"
        "    a = +a * -1;\n"
        "}\n");
    AstAssign *s1, *s2, *s3;
    AstUnary *outer_not, *inner_not, *neg, *pos;
    AstBinary *mul;
    CHECK(r.parse_ok);
    s1 = (AstAssign *)r.program->body->items[2];
    s2 = (AstAssign *)r.program->body->items[3];
    s3 = (AstAssign *)r.program->body->items[4];

    outer_not = (AstUnary *)s1->value;        /* !(!flag) */
    CHECK(outer_not->op == AST_UNARY_NOT);
    inner_not = (AstUnary *)outer_not->operand;
    CHECK(inner_not->op == AST_UNARY_NOT);
    CHECK(inner_not->operand->kind == AST_IDENTIFIER);

    neg = (AstUnary *)s2->value;
    CHECK(neg->op == AST_UNARY_NEG);

    mul = (AstBinary *)s3->value;             /* (+a) * (-1) */
    CHECK(mul->op == AST_BIN_MUL);
    pos = (AstUnary *)mul->lhs;
    CHECK(pos->op == AST_UNARY_POS);
    neg = (AstUnary *)mul->rhs;
    CHECK(neg->op == AST_UNARY_NEG);
    CHECK(((AstIntLiteral *)neg->operand)->value == 1);
    parse_result_free(&r);
}

static void test_parenthesized_expression(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    int a; int b; int c;\n"
        "    a = (a + b) * c;\n"
        "}\n");
    AstBinary *mul;
    AstBinary *add;
    CHECK(r.parse_ok);
    mul = (AstBinary *)((AstAssign *)r.program->body->items[3])->value;
    CHECK(mul->op == AST_BIN_MUL);
    add = (AstBinary *)mul->lhs;
    CHECK(add->op == AST_BIN_ADD);
    /* 括号表达式节点覆盖含括号的范围："(a + b)" */
    SPAN_OK(add->base.span, 3, 9, 46, 7);
    parse_result_free(&r);
}

/* else 与最近的、尚未匹配 else 的 if 配对 */
static void test_dangling_else_binds_to_inner_if(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    bool a; bool b; int x;\n"
        "    if (a) if (b) x = 1; else x = 2;\n"
        "}\n");
    AstIf *outer_if, *inner_if;
    CHECK(r.parse_ok);
    outer_if = (AstIf *)r.program->body->items[3];
    CHECK(outer_if->base.kind == AST_IF);
    CHECK(outer_if->else_branch == NULL);
    inner_if = (AstIf *)outer_if->then_branch;
    CHECK(inner_if->base.kind == AST_IF);
    CHECK(inner_if->else_branch != NULL);
    CHECK(((AstAssign *)inner_if->else_branch)->value->kind == AST_INT_LITERAL);
    CHECK(((AstIntLiteral *)((AstAssign *)inner_if->else_branch)->value)->value == 2);
    parse_result_free(&r);
}

static void test_if_while_single_statement_bodies(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    int a;\n"
        "    if (a > 0) a = 1;\n"
        "    while (a > 0) a = a - 1;\n"
        "    while (a > 0) ;\n"
        "    if (a > 0) { a = 2; } else a = 3;\n"
        "}\n");
    AstBlock *body;
    AstIf *if1;
    AstWhile *w1;
    CHECK(r.parse_ok);
    body = r.program->body;
    CHECK(body->count == 5);
    if1 = (AstIf *)body->items[1];
    CHECK(if1->then_branch->kind == AST_ASSIGN);   /* 单条语句，无花括号 */
    w1 = (AstWhile *)body->items[2];
    CHECK(w1->body->kind == AST_ASSIGN);
    CHECK(((AstWhile *)body->items[3])->body->kind == AST_EMPTY);  /* 空语句 */
    CHECK(((AstIf *)body->items[4])->else_branch->kind == AST_ASSIGN);
    parse_result_free(&r);
}

static void test_declaration_not_allowed_as_bare_controlled_statement(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    bool a;\n"
        "    if (a) int b = 1;\n"
        "}\n");
    CHECK(!r.parse_ok);
    CHECK(r.program == NULL);
    CHECK(test_diag_count(&r.lex.diags, DIAG_PARSER) == 1);
    parse_result_free(&r);
}

static void test_missing_semicolon_error_position(void) {
    ParseResult r = parse_string(
        "int main()\n"
        "{\n"
        "    int a = 1\n"
        "    a = a + 1;\n"
        "}\n");
    CHECK(!r.parse_ok);
    CHECK(r.program == NULL);
    CHECK(test_diag_count(&r.lex.diags, DIAG_PARSER) == 1);
    /* 错误指向声明末尾预期出现分号的位置 */
    CHECK(r.lex.diags.data[0].span.line == 4);
    CHECK(r.lex.diags.data[0].span.column == 5);
    CHECK(strstr(r.lex.diags.data[0].message, "缺少") != NULL);
    parse_result_free(&r);
}

static void test_error_recovery_collects_multiple_errors(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    int a = 1\n"
        "    b = 2\n"
        "    c = 3;\n"
        "}\n");
    CHECK(!r.parse_ok);
    /* 恐慌模式恢复：缺分号声明、缺分号赋值各报一处 */
    CHECK(test_diag_count(&r.lex.diags, DIAG_PARSER) == 2);
    parse_result_free(&r);
}

static void test_unclosed_block(void) {
    ParseResult r = parse_string("int main() { int a = 1;");
    CHECK(!r.parse_ok);
    CHECK(test_diag_count(&r.lex.diags, DIAG_PARSER) >= 1);
    parse_result_free(&r);
}

static void test_rejects_return_statement(void) {
    ParseResult r = parse_string("int main() { return 0; }");
    CHECK(!r.parse_ok);
    CHECK(test_diag_count(&r.lex.diags, DIAG_PARSER) == 1);
    CHECK(strstr(r.lex.diags.data[0].message, "return") != NULL);
    parse_result_free(&r);
}

static void test_rejects_unsupported_statements(void) {
    static const char *cases[] = {
        "int main() { for (;;) ; }",
        "int main() { break; }",
        "int main() { continue; }",
        "int main() { do ; while (1); }",
    };
    size_t i;
    for (i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        ParseResult r = parse_string(cases[i]);
        CHECK(!r.parse_ok);
        CHECK(test_diag_count(&r.lex.diags, DIAG_PARSER) >= 1);
        CHECK(strstr(r.lex.diags.data[0].message, "不支持") != NULL);
        parse_result_free(&r);
    }
}

static void test_rejects_comma_declaration(void) {
    /* ',' 是词法合法的界符（store 使用），但声明不支持逗号分隔，
     * 在语法阶段被拒绝 */
    ParseResult r = parse_string("int main() { int a, b; }");
    CHECK(r.lex.lex_ok);
    CHECK(!r.parse_ok);
    CHECK(r.program == NULL);
    CHECK(test_diag_count(&r.lex.diags, DIAG_LEXER) == 0);
    CHECK(test_diag_count(&r.lex.diags, DIAG_PARSER) >= 1);
    parse_result_free(&r);
}

static void test_rejects_expression_statement(void) {
    ParseResult r = parse_string(
        "int main() { int a; a + 1; }");
    CHECK(!r.parse_ok);
    CHECK(strstr(r.lex.diags.data[0].message, "表达式不能单独作为语句") != NULL);
    parse_result_free(&r);

    {
        ParseResult r2 = parse_string("int main() { f(); }");
        CHECK(!r2.parse_ok);
        parse_result_free(&r2);
    }
}

static void test_rejects_chained_assignment(void) {
    ParseResult r = parse_string(
        "int main() { int a; int b; a = b = 1; }");
    CHECK(!r.parse_ok);
    CHECK(test_diag_count(&r.lex.diags, DIAG_PARSER) == 1);
    CHECK(strstr(r.lex.diags.data[0].message, "链式赋值") != NULL);
    parse_result_free(&r);
}

static void test_rejects_bad_entry(void) {
    ParseResult r1 = parse_string("int foo() {}");
    CHECK(!r1.parse_ok);
    CHECK(strstr(r1.lex.diags.data[0].message, "main") != NULL);
    parse_result_free(&r1);

    {
        ParseResult r2 = parse_string("main() {}");
        CHECK(!r2.parse_ok);
        parse_result_free(&r2);
    }
    {
        ParseResult r3 = parse_string("int main(int x) {}");
        CHECK(!r3.parse_ok);
        CHECK(strstr(r3.lex.diags.data[0].message, "参数") != NULL);
        parse_result_free(&r3);
    }
    {
        ParseResult r4 = parse_string("int main() {} int");
        CHECK(!r4.parse_ok);
        CHECK(strstr(r4.lex.diags.data[0].message, "之后不允许") != NULL);
        parse_result_free(&r4);
    }
    {
        ParseResult r5 = parse_string("int main() { else ; }");
        CHECK(!r5.parse_ok);
        parse_result_free(&r5);
    }
}

static void test_builtin_io_syntax(void) {
    /* 内建表达式 read_byte()/load 与内建语句 write_byte/store/printi/printb */
    const char *src =
        "int main()\n"
        "{\n"
        "    int a = read_byte();\n"
        "    int addr = 1;\n"
        "    write_byte(a + 1);\n"
        "    store(addr, a * 2);\n"
        "    a = load(addr);\n"
        "    printi(a);\n"
        "    printb(a > 0);\n"
        "}\n";
    ParseResult r = parse_string(src);
    AstBlock *body;
    AstDeclaration *decl_a;
    AstStore *store;
    AstAssign *assign;
    CHECK(r.parse_ok);
    body = r.program->body;
    CHECK(body->count == 7);
    decl_a = (AstDeclaration *)body->items[0];
    CHECK(decl_a->base.kind == AST_DECLARATION);
    CHECK(decl_a->init != NULL && decl_a->init->kind == AST_READ_BYTE);
    /* 语句节点结构与表达式类型 */
    CHECK(body->items[2]->kind == AST_WRITE_BYTE);
    CHECK(((AstWriteByte *)body->items[2])->value->kind == AST_BINARY);
    CHECK(body->items[3]->kind == AST_STORE);
    store = (AstStore *)body->items[3];
    CHECK(store->address->kind == AST_IDENTIFIER);
    CHECK(store->value->kind == AST_BINARY);
    assign = (AstAssign *)body->items[4];
    CHECK(assign->base.kind == AST_ASSIGN);
    CHECK(assign->value->kind == AST_LOAD);
    CHECK(((AstLoad *)assign->value)->address->kind == AST_IDENTIFIER);
    CHECK(body->items[5]->kind == AST_PRINT_INT);
    CHECK(body->items[6]->kind == AST_PRINT_BOOL);
    CHECK(((AstPrintBool *)body->items[6])->value->kind == AST_BINARY);
    /* read_byte() 可作为子表达式参与运算 */
    {
        ParseResult r2 = parse_string("int main() { int x = read_byte() + load(1); }");
        AstDeclaration *decl;
        AstBinary *sum;
        CHECK(r2.parse_ok);
        decl = (AstDeclaration *)r2.program->body->items[0];
        sum = (AstBinary *)decl->init;
        CHECK(sum->base.kind == AST_BINARY && sum->op == AST_BIN_ADD);
        CHECK(sum->lhs->kind == AST_READ_BYTE);
        CHECK(sum->rhs->kind == AST_LOAD);
        parse_result_free(&r2);
    }
    parse_result_free(&r);
}

static void test_builtin_names_without_paren_are_identifiers(void) {
    /* 内建名后无 "(" 时仍是普通标识符：可声明、可引用 */
    const char *src =
        "int main()\n"
        "{\n"
        "    int load = 1;\n"
        "    int read_byte = 2;\n"
        "    int x = load + read_byte;\n"
        "    load = read_byte;\n"
        "}\n";
    ParseResult r = parse_string(src);
    AstBlock *body;
    AstBinary *sum;
    AstAssign *assign;
    CHECK(r.parse_ok);
    body = r.program->body;
    sum = (AstBinary *)((AstDeclaration *)body->items[2])->init;
    CHECK(sum->base.kind == AST_BINARY);
    CHECK(sum->lhs->kind == AST_IDENTIFIER);
    CHECK(sum->rhs->kind == AST_IDENTIFIER);
    assign = (AstAssign *)body->items[3];
    CHECK(assign->value->kind == AST_IDENTIFIER);
    parse_result_free(&r);
}

static void test_builtin_io_errors(void) {
    /* write_byte 缺参数、store 缺逗号、read_byte 带参数、printi 缺分号 */
    ParseResult r1 = parse_string("int main() { write_byte(); }");
    CHECK(!r1.parse_ok);
    parse_result_free(&r1);

    {
        ParseResult r2 = parse_string("int main() { store(1); }");
        CHECK(!r2.parse_ok);
        parse_result_free(&r2);
    }
    {
        ParseResult r3 = parse_string("int main() { int x = read_byte(1); }");
        CHECK(!r3.parse_ok);
        parse_result_free(&r3);
    }
    {
        ParseResult r4 = parse_string("int main() { printi(1) }");
        CHECK(!r4.parse_ok);
        parse_result_free(&r4);
    }
    /* 内建表达式不能单独作为语句 */
    {
        ParseResult r5 = parse_string("int main() { read_byte(); }");
        CHECK(!r5.parse_ok);
        parse_result_free(&r5);
    }
}

static void test_non_keyword_identifier_assign_allowed(void) {
    ParseResult r = parse_string(
        "int main() {\n"
        "    int print = 1;\n"
        "    print = print + 2;\n"
        "}\n");
    CHECK(r.parse_ok);
    CHECK(r.program != NULL);
    CHECK(r.program->body->count == 2);
    CHECK(r.program->body->items[1]->kind == AST_ASSIGN);
    parse_result_free(&r);
}

static void test_parse_error_stops_before_semantic_stage(void) {
    /* 词法失败时不得进行语法分析（规格 4.1 节） */
    LexResult lex = lex_string("int a = 1 @ 2;");
    AstProgram *program = NULL;
    CHECK(!lex.lex_ok);
    CHECK(!parser_parse(&lex.tokens, &program, &lex.diags));
    CHECK(program == NULL);
    lex_result_free(&lex);
}

REGISTER_TEST(test_minimal_program)
REGISTER_TEST(test_spec_example_full_program)
REGISTER_TEST(test_spec_examples_logic_and_while)
REGISTER_TEST(test_precedence_layers)
REGISTER_TEST(test_left_associativity)
REGISTER_TEST(test_unary_right_associativity)
REGISTER_TEST(test_parenthesized_expression)
REGISTER_TEST(test_dangling_else_binds_to_inner_if)
REGISTER_TEST(test_if_while_single_statement_bodies)
REGISTER_TEST(test_declaration_not_allowed_as_bare_controlled_statement)
REGISTER_TEST(test_missing_semicolon_error_position)
REGISTER_TEST(test_error_recovery_collects_multiple_errors)
REGISTER_TEST(test_unclosed_block)
REGISTER_TEST(test_rejects_return_statement)
REGISTER_TEST(test_rejects_unsupported_statements)
REGISTER_TEST(test_rejects_comma_declaration)
REGISTER_TEST(test_rejects_expression_statement)
REGISTER_TEST(test_rejects_chained_assignment)
REGISTER_TEST(test_rejects_bad_entry)
REGISTER_TEST(test_non_keyword_identifier_assign_allowed)
REGISTER_TEST(test_builtin_io_syntax)
REGISTER_TEST(test_builtin_names_without_paren_are_identifiers)
REGISTER_TEST(test_builtin_io_errors)
REGISTER_TEST(test_parse_error_stops_before_semantic_stage)

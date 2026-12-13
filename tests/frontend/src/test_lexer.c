#include "test_framework.h"
#include "test_util.h"

/* ------------------------------------------------------------------ */
/* 词法分析单元测试：覆盖每类 Token、最长匹配、注释、位置、非法字符、      */
/* 未闭合注释和整数范围（测试方案 2.1 节词法行）。                        */
/* ------------------------------------------------------------------ */

static void test_empty_source_yields_only_eof(void) {
    LexResult r = lex_string("");
    CHECK(r.lex_ok);
    CHECK(r.tokens.count == 1);
    CHECK(r.tokens.tokens[0].kind == TOK_EOF);
    CHECK(r.tokens.tokens[0].id == 1);
    CHECK_SPAN(r.tokens.tokens[0].span, 1, 1, 0, 0);
    lex_result_free(&r);
}

static void test_keywords_and_identifiers(void) {
    LexResult r = lex_string("int bool true false if else while main _x x1 Sum");
    const TokenKind expect[] = {
        TOK_INT, TOK_BOOL, TOK_TRUE, TOK_FALSE, TOK_IF, TOK_ELSE, TOK_WHILE,
        TOK_IDENTIFIER, TOK_IDENTIFIER, TOK_IDENTIFIER, TOK_IDENTIFIER
    };
    size_t i;
    CHECK(r.lex_ok);
    CHECK(r.tokens.count == sizeof(expect) / sizeof(expect[0]) + 1);
    for (i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
        CHECK(r.tokens.tokens[i].kind == expect[i]);
        CHECK(r.tokens.tokens[i].id == i + 1);
    }
    CHECK_STREQ(r.tokens.tokens[7].lexeme, "main");  /* main 不是关键字 */
    CHECK_STREQ(r.tokens.tokens[8].lexeme, "_x");
    CHECK_STREQ(r.tokens.tokens[9].lexeme, "x1");
    CHECK_STREQ(r.tokens.tokens[10].lexeme, "Sum");
    CHECK(r.tokens.tokens[10].kind == TOK_IDENTIFIER);
    CHECK(r.tokens.tokens[r.tokens.count - 1].kind == TOK_EOF);
    lex_result_free(&r);
}

static void test_integer_literals(void) {
    LexResult r = lex_string("0 007 2147483647");
    CHECK(r.lex_ok);
    CHECK(r.tokens.count == 4);
    CHECK(r.tokens.tokens[0].kind == TOK_INTEGER);
    CHECK(r.tokens.tokens[0].int_value == 0);
    CHECK(r.tokens.tokens[0].has_literal);
    CHECK(r.tokens.tokens[1].int_value == 7);   /* 前导零不改变进制 */
    CHECK(r.tokens.tokens[1].span.length == 3);
    CHECK(r.tokens.tokens[2].int_value == 2147483647);
    lex_result_free(&r);
}

static void test_operator_longest_match(void) {
    LexResult r = lex_string("< <= > >= == != && || ! = + - * / { } ( ) ;");
    const TokenKind expect[] = {
        TOK_LT, TOK_LE, TOK_GT, TOK_GE, TOK_EQ, TOK_NE, TOK_AND, TOK_OR,
        TOK_NOT, TOK_ASSIGN, TOK_PLUS, TOK_MINUS, TOK_STAR, TOK_SLASH,
        TOK_LBRACE, TOK_RBRACE, TOK_LPAREN, TOK_RPAREN, TOK_SEMICOLON
    };
    size_t i;
    CHECK(r.lex_ok);
    CHECK(r.tokens.count == sizeof(expect) / sizeof(expect[0]) + 1);
    for (i = 0; i < sizeof(expect) / sizeof(expect[0]); i++) {
        CHECK(r.tokens.tokens[i].kind == expect[i]);
    }
    lex_result_free(&r);
}

static void test_single_ampersand_and_pipe_are_errors(void) {
    LexResult r = lex_string("a & b | c");
    CHECK(!r.lex_ok);
    CHECK(r.tokens.count == 4);  /* a b c EOF：错误字符被跳过 */
    CHECK(test_diag_count(&r.diags, DIAG_LEXER) == 2);
    CHECK(r.diags.data[0].span.line == 1);
    CHECK(r.diags.data[0].span.column == 3);
    CHECK(r.diags.data[1].span.column == 7);
    lex_result_free(&r);
}

static void test_illegal_char_reports_and_continues(void) {
    LexResult r = lex_string("int a = 1 @ 2;");
    CHECK(!r.lex_ok);
    CHECK(test_diag_count(&r.diags, DIAG_LEXER) == 1);
    CHECK(r.diags.data[0].span.column == 11);
    CHECK(r.diags.data[0].span.length == 1);
    /* 继续扫描：后续 Token 仍完整 */
    CHECK(r.tokens.count == 7);
    CHECK(r.tokens.tokens[0].kind == TOK_INT);
    CHECK(r.tokens.tokens[r.tokens.count - 2].kind == TOK_SEMICOLON);
    CHECK(r.tokens.tokens[r.tokens.count - 1].kind == TOK_EOF);
    lex_result_free(&r);
}

static void test_line_and_column_positions(void) {
    LexResult r = lex_string("int a;\n  bool b;\n\ta = 1;");
    CHECK(r.lex_ok);
    CHECK(r.tokens.count == 11);
    CHECK_SPAN(r.tokens.tokens[0].span, 1, 1, 0, 3);    /* int */
    CHECK_SPAN(r.tokens.tokens[1].span, 1, 5, 4, 1);    /* a */
    CHECK_SPAN(r.tokens.tokens[2].span, 1, 6, 5, 1);    /* ; */
    CHECK_SPAN(r.tokens.tokens[3].span, 2, 3, 9, 4);    /* bool */
    CHECK_SPAN(r.tokens.tokens[4].span, 2, 8, 14, 1);   /* b */
    CHECK_SPAN(r.tokens.tokens[6].span, 3, 2, 18, 1);   /* tab 计为一列 */
    CHECK_SPAN(r.tokens.tokens[7].span, 3, 4, 20, 1);   /* = */
    CHECK_SPAN(r.tokens.tokens[8].span, 3, 6, 22, 1);   /* 1 */
    CHECK_SPAN(r.tokens.tokens[9].span, 3, 7, 23, 1);   /* ; */
    CHECK_SPAN(r.tokens.tokens[10].span, 3, 8, 24, 0);  /* EOF */
    lex_result_free(&r);
}

static void test_comments_produce_no_tokens(void) {
    LexResult r = lex_string(
        "// line comment\n"
        "int /* inline */ a; /* multi\n"
        "line */ bool b;\n");
    CHECK(r.lex_ok);
    CHECK(r.tokens.count == 7);
    CHECK(r.tokens.tokens[0].kind == TOK_INT);
    CHECK(r.tokens.tokens[1].kind == TOK_IDENTIFIER);
    CHECK(r.tokens.tokens[2].kind == TOK_SEMICOLON);
    CHECK(r.tokens.tokens[3].kind == TOK_BOOL);
    CHECK_SPAN(r.tokens.tokens[3].span, 3, 9, 53, 4);
    lex_result_free(&r);
}

static void test_unterminated_block_comment(void) {
    LexResult r = lex_string("int a; /* open\ncomment");
    CHECK(!r.lex_ok);
    CHECK(test_diag_count(&r.diags, DIAG_LEXER) == 1);
    /* 位置指向注释起点 */
    CHECK_SPAN(r.diags.data[0].span, 1, 8, 7, 2);
    CHECK(r.tokens.count == 4);  /* int a ; EOF */
    lex_result_free(&r);
}

static void test_integer_out_of_range(void) {
    LexResult r1 = lex_string("2147483648");
    CHECK(!r1.lex_ok);
    CHECK(test_diag_count(&r1.diags, DIAG_LEXER) == 1);
    CHECK_SPAN(r1.diags.data[0].span, 1, 1, 0, 10);
    CHECK(r1.tokens.tokens[0].kind == TOK_INTEGER);  /* Token 仍生成，便于报错定位 */
    lex_result_free(&r1);

    {
        LexResult r2 = lex_string("99999999999999999999999999");
        CHECK(!r2.lex_ok);
        CHECK(test_diag_count(&r2.diags, DIAG_LEXER) == 1);
        lex_result_free(&r2);
    }
}

static void test_non_ascii_identifier_char_is_error(void) {
    LexResult r = lex_string("int 变量;");
    CHECK(!r.lex_ok);
    /* 两个非 ASCII 字符各自报告一次非法字符 */
    CHECK(test_diag_count(&r.diags, DIAG_LEXER) == 2);
    CHECK(r.diags.data[0].span.column == 5);
    lex_result_free(&r);
}

static void test_crlf_and_mixed_whitespace(void) {
    LexResult r = lex_string("int a;\r\nbool b;\r\n");
    CHECK(r.lex_ok);
    CHECK(r.tokens.count == 7);
    CHECK_SPAN(r.tokens.tokens[3].span, 2, 1, 8, 4);
    lex_result_free(&r);
}

static void test_illegal_word_number_followed_by_identifier(void) {
    LexResult r = lex_string("int x = 123abc;");
    CHECK(!r.lex_ok);
    CHECK(test_diag_count(&r.diags, DIAG_LEXER) == 1);
    CHECK_SPAN(r.diags.data[0].span, 1, 9, 8, 6);
    CHECK(strstr(r.diags.data[0].message, "123abc") != NULL);
    /* 非法单词被整体跳过，后续分号与 EOF 保持完整 */
    CHECK(r.tokens.count == 5);
    CHECK(r.tokens.tokens[3].kind == TOK_SEMICOLON);
    CHECK(r.tokens.tokens[4].kind == TOK_EOF);
    lex_result_free(&r);
}

static void test_token_kind_names(void) {
    CHECK_STREQ(token_kind_name(TOK_INT), "INT");
    CHECK_STREQ(token_kind_name(TOK_IDENTIFIER), "IDENTIFIER");
    CHECK_STREQ(token_kind_name(TOK_EOF), "EOF");
    CHECK_STREQ(token_kind_name(TOK_SEMICOLON), "SEMICOLON");
}

REGISTER_TEST(test_empty_source_yields_only_eof)
REGISTER_TEST(test_keywords_and_identifiers)
REGISTER_TEST(test_integer_literals)
REGISTER_TEST(test_operator_longest_match)
REGISTER_TEST(test_single_ampersand_and_pipe_are_errors)
REGISTER_TEST(test_illegal_char_reports_and_continues)
REGISTER_TEST(test_line_and_column_positions)
REGISTER_TEST(test_comments_produce_no_tokens)
REGISTER_TEST(test_unterminated_block_comment)
REGISTER_TEST(test_integer_out_of_range)
REGISTER_TEST(test_non_ascii_identifier_char_is_error)
REGISTER_TEST(test_crlf_and_mixed_whitespace)
REGISTER_TEST(test_illegal_word_number_followed_by_identifier)
REGISTER_TEST(test_token_kind_names)

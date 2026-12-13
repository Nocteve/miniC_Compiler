#include "minic/ast.h"
#include "minic/token.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------------ */
/* 递归下降语法分析器。函数层次直接对应规格 EBNF，表达式优先级由分析      */
/* 函数分层实现；二元运算左结合，一元运算右结合。所有状态集中在 Parser    */
/* 结构体中，无全局编译状态。                                            */
/* ------------------------------------------------------------------ */

typedef struct {
    const TokenStream *ts;
    size_t pos;
    DiagnosticList *diags;
    AstContext *ctx;
    bool had_error;
} Parser;

static const Token *parser_peek(Parser *p) {
    if (p->pos >= p->ts->count) {
        return &p->ts->tokens[p->ts->count - 1];  /* EOF */
    }
    return &p->ts->tokens[p->pos];
}

static const Token *parser_previous(Parser *p) {
    if (p->pos == 0) return &p->ts->tokens[0];
    return &p->ts->tokens[p->pos - 1];
}

/* 查看当前 Token 之后的下一个 Token（越界时返回 EOF）。 */
static const Token *parser_peek_next(Parser *p) {
    if (p->pos + 1 >= p->ts->count) {
        return &p->ts->tokens[p->ts->count - 1];  /* EOF */
    }
    return &p->ts->tokens[p->pos + 1];
}

static bool parser_check(Parser *p, TokenKind kind) {
    return parser_peek(p)->kind == kind;
}

static const Token *parser_advance(Parser *p) {
    const Token *tok = parser_peek(p);
    if (tok->kind != TOK_EOF) p->pos++;
    return tok;
}

static bool parser_match(Parser *p, TokenKind kind) {
    if (!parser_check(p, kind)) return false;
    parser_advance(p);
    return true;
}

static void parser_error_at(Parser *p, const Token *tok, const char *fmt, ...) {
    char buf[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    diag_report(p->diags, DIAG_PARSER, tok->span, "%s", buf);
    p->had_error = true;
}

static void parser_error(Parser *p, const char *fmt, ...) {
    char buf[256];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    diag_report(p->diags, DIAG_PARSER, parser_peek(p)->span, "%s", buf);
    p->had_error = true;
}

/* 恐慌模式恢复：跳到下一个语句边界（分号已消费处、"}" 或语句开头），
 * 以便继续分析并收集更多错误。 */
static void parser_synchronize(Parser *p) {
    for (;;) {
        const Token *tok = parser_peek(p);
        if (tok->kind == TOK_EOF) return;
        if (parser_previous(p)->kind == TOK_SEMICOLON) return;
        switch (tok->kind) {
            case TOK_RBRACE:
            case TOK_LBRACE:
            case TOK_IF:
            case TOK_WHILE:
            case TOK_INT:
            case TOK_BOOL:
            case TOK_IDENTIFIER:  /* 赋值语句起点 */
                return;
            default:
                break;
        }
        parser_advance(p);
    }
}

/* 期待特定 Token，缺失时报告错误并返回 NULL（不消费当前 Token）。 */
static const Token *parser_expect(Parser *p, TokenKind kind, const char *what) {
    if (parser_check(p, kind)) {
        return parser_advance(p);
    }
    parser_error(p, "缺少 %s（遇到 \"%s\"）", what, parser_peek(p)->lexeme);
    return NULL;
}

/* 节点跨度：从 first 到上一个已消费 Token 的末尾。 */
static SourceSpan parser_span_from(Parser *p, const Token *first) {
    const Token *last = parser_previous(p);
    SourceSpan span = first->span;
    span.length = (last->span.offset + last->span.length) - span.offset;
    return span;
}

static void *parser_oom(Parser *p) {
    SourceSpan span = parser_peek(p)->span;
    diag_report(p->diags, DIAG_INTERNAL, span, "%s", "内存分配失败：无法创建 AST 节点");
    p->had_error = true;
    return NULL;
}

/* ------------------------------------------------------------------ */
/* 表达式：优先级分层                                                   */
/* ------------------------------------------------------------------ */

static AstNode *parse_expression(Parser *p);

/* 通用左结合二元层：sub 解析更高优先级的层，ops 为本层运算符集合。 */
static AstNode *parse_binary_level(Parser *p, AstNode *(*sub)(Parser *),
                                   const TokenKind *ops, size_t op_count) {
    AstNode *lhs = sub(p);
    if (!lhs) return NULL;
    for (;;) {
        const Token *op = parser_peek(p);
        size_t i;
        bool matched = false;
        AstBinaryOp bin_op = AST_BIN_ADD;
        for (i = 0; i < op_count; i++) {
            if (op->kind == ops[i]) {
                matched = true;
                break;
            }
        }
        if (!matched) break;
        parser_advance(p);
        AstNode *rhs = sub(p);
        AstBinary *node;
        if (!rhs) return NULL;
        switch (op->kind) {
            case TOK_PLUS:    bin_op = AST_BIN_ADD; break;
            case TOK_MINUS:   bin_op = AST_BIN_SUB; break;
            case TOK_STAR:    bin_op = AST_BIN_MUL; break;
            case TOK_SLASH:   bin_op = AST_BIN_DIV; break;
            case TOK_LT:      bin_op = AST_BIN_LT;  break;
            case TOK_GT:      bin_op = AST_BIN_GT;  break;
            case TOK_LE:      bin_op = AST_BIN_LE;  break;
            case TOK_GE:      bin_op = AST_BIN_GE;  break;
            case TOK_EQ:      bin_op = AST_BIN_EQ;  break;
            case TOK_NE:      bin_op = AST_BIN_NE;  break;
            case TOK_AND:     bin_op = AST_BIN_AND; break;
            case TOK_OR:      bin_op = AST_BIN_OR;  break;
            default:          bin_op = AST_BIN_ADD; break;
        }
        /* 跨度从左操作数起点覆盖到右操作数终点 */
        node = ast_binary_new(p->ctx, bin_op, lhs, rhs, lhs->span);
        if (!node) return parser_oom(p);
        node->base.span.length =
            (rhs->span.offset + rhs->span.length) - node->base.span.offset;
        lhs = (AstNode *)node;
    }
    return lhs;
}

/* 内建表达式名：read_byte() 与 load(address)。仅当标识符后紧跟 "("
 * 时按内建语法解析，普通变量引用不受影响。 */
static bool is_builtin_expression_start(Parser *p) {
    const Token *tok = parser_peek(p);
    if (tok->kind != TOK_IDENTIFIER)
        return false;
    if (strcmp(tok->lexeme, "read_byte") != 0 && strcmp(tok->lexeme, "load") != 0)
        return false;
    return parser_peek_next(p)->kind == TOK_LPAREN;
}

/* 内建语句名：write_byte(expr); store(a, x); printi(expr); printb(expr); */
static bool is_builtin_statement_start(Parser *p) {
    const Token *tok = parser_peek(p);
    if (tok->kind != TOK_IDENTIFIER)
        return false;
    if (strcmp(tok->lexeme, "write_byte") != 0 && strcmp(tok->lexeme, "store") != 0 &&
        strcmp(tok->lexeme, "printi") != 0 && strcmp(tok->lexeme, "printb") != 0)
        return false;
    return parser_peek_next(p)->kind == TOK_LPAREN;
}

/* builtinExpression = "read_byte" "(" ")" | "load" "(" expression ")" */
static AstNode *parse_builtin_expression(Parser *p) {
    const Token *name = parser_advance(p);  /* read_byte | load */
    bool is_read_byte = strcmp(name->lexeme, "read_byte") == 0;
    AstNode *address = NULL;

    if (!parser_expect(p, TOK_LPAREN, "'('")) {
        parser_synchronize(p);
        return NULL;
    }
    if (!is_read_byte) {
        address = parse_expression(p);
        if (!address) {
            parser_synchronize(p);
            return NULL;
        }
    }
    if (!parser_expect(p, TOK_RPAREN, "')'")) {
        parser_synchronize(p);
        return NULL;
    }
    if (is_read_byte) {
        AstReadByte *node = ast_read_byte_new(p->ctx, parser_span_from(p, name));
        if (!node) return parser_oom(p);
        return (AstNode *)node;
    }
    {
        AstLoad *node = ast_load_new(p->ctx, address, parser_span_from(p, name));
        if (!node) return parser_oom(p);
        return (AstNode *)node;
    }
}

static AstNode *parse_primary(Parser *p) {
    const Token *tok = parser_peek(p);

    if (is_builtin_expression_start(p))
        return parse_builtin_expression(p);
    if (tok->kind == TOK_INTEGER) {
        parser_advance(p);
        return (AstNode *)ast_int_literal_new(p->ctx, tok->int_value, tok->span);
    }
    if (tok->kind == TOK_TRUE || tok->kind == TOK_FALSE) {
        parser_advance(p);
        return (AstNode *)ast_bool_literal_new(p->ctx, tok->kind == TOK_TRUE, tok->span);
    }
    if (tok->kind == TOK_IDENTIFIER) {
        parser_advance(p);
        return (AstNode *)ast_identifier_new(p->ctx, tok->lexeme, tok->span, tok->span);
    }
    if (tok->kind == TOK_LPAREN) {
        const Token *open = parser_advance(p);
        AstNode *inner = parse_expression(p);
        const Token *close;
        SourceSpan span;
        if (!inner) return NULL;
        close = parser_expect(p, TOK_RPAREN, "')'");
        if (!close) return NULL;
        span = open->span;
        span.length = (close->span.offset + close->span.length) - span.offset;
        inner->span = span;  /* 括号表达式节点覆盖含括号的范围 */
        return inner;
    }
    parser_error(p, "非法表达式（遇到 \"%s\"）", tok->lexeme);
    return NULL;
}

static AstNode *parse_unary(Parser *p) {
    const Token *tok = parser_peek(p);
    if (tok->kind == TOK_PLUS || tok->kind == TOK_MINUS || tok->kind == TOK_NOT) {
        AstUnaryOp op = tok->kind == TOK_PLUS ? AST_UNARY_POS
                      : tok->kind == TOK_MINUS ? AST_UNARY_NEG : AST_UNARY_NOT;
        AstNode *operand;
        AstUnary *node;
        parser_advance(p);
        operand = parse_unary(p);   /* 右结合 */
        if (!operand) return NULL;
        node = ast_unary_new(p->ctx, op, operand, parser_span_from(p, tok));
        if (!node) return parser_oom(p);
        return (AstNode *)node;
    }
    return parse_primary(p);
}

static AstNode *parse_multiplicative(Parser *p) {
    static const TokenKind ops[] = {TOK_STAR, TOK_SLASH};
    return parse_binary_level(p, parse_unary, ops, sizeof(ops) / sizeof(ops[0]));
}

static AstNode *parse_additive(Parser *p) {
    static const TokenKind ops[] = {TOK_PLUS, TOK_MINUS};
    return parse_binary_level(p, parse_multiplicative, ops, sizeof(ops) / sizeof(ops[0]));
}

static AstNode *parse_relational(Parser *p) {
    static const TokenKind ops[] = {TOK_LT, TOK_GT, TOK_LE, TOK_GE};
    return parse_binary_level(p, parse_additive, ops, sizeof(ops) / sizeof(ops[0]));
}

static AstNode *parse_equality(Parser *p) {
    static const TokenKind ops[] = {TOK_EQ, TOK_NE};
    return parse_binary_level(p, parse_relational, ops, sizeof(ops) / sizeof(ops[0]));
}

static AstNode *parse_logical_and(Parser *p) {
    static const TokenKind ops[] = {TOK_AND};
    return parse_binary_level(p, parse_equality, ops, sizeof(ops) / sizeof(ops[0]));
}

static AstNode *parse_expression(Parser *p) {
    static const TokenKind ops[] = {TOK_OR};
    return parse_binary_level(p, parse_logical_and, ops, sizeof(ops) / sizeof(ops[0]));
}

/* ------------------------------------------------------------------ */
/* 语句与声明                                                           */
/* ------------------------------------------------------------------ */

static AstNode *parse_block(Parser *p);
static AstNode *parse_statement(Parser *p);

static AstNode *parse_declaration(Parser *p) {
    const Token *type_tok = parser_advance(p);  /* int | bool，调用方已检查 */
    const Token *name;
    AstType type = type_tok->kind == TOK_INT ? AST_TYPE_INT : AST_TYPE_BOOL;
    AstNode *init = NULL;
    const Token *semi;
    AstDeclaration *decl;

    name = parser_expect(p, TOK_IDENTIFIER, "变量名");
    if (!name) {
        parser_synchronize(p);
        return NULL;
    }
    if (parser_match(p, TOK_ASSIGN)) {
        init = parse_expression(p);
        if (!init) {
            parser_synchronize(p);
            return NULL;
        }
    }
    semi = parser_expect(p, TOK_SEMICOLON, "';'");
    if (!semi) {
        parser_synchronize(p);
        return NULL;
    }
    decl = ast_declaration_new(p->ctx, type, name->lexeme, name->span,
                               init, parser_span_from(p, type_tok));
    if (!decl) return parser_oom(p);
    return (AstNode *)decl;
}

static AstNode *parse_if_statement(Parser *p, const Token *if_tok) {
    AstNode *cond;
    AstNode *then_branch;
    AstNode *else_branch = NULL;
    AstIf *node;

    if (!parser_expect(p, TOK_LPAREN, "'('")) {
        parser_synchronize(p);
        return NULL;
    }
    cond = parse_expression(p);
    if (!cond) {
        parser_synchronize(p);
        return NULL;
    }
    if (!parser_expect(p, TOK_RPAREN, "')'")) {
        parser_synchronize(p);
        return NULL;
    }
    then_branch = parse_statement(p);
    if (!then_branch) return NULL;
    /* else 与最近的、尚未匹配 else 的 if 配对（递归下降天然保证） */
    if (parser_match(p, TOK_ELSE)) {
        else_branch = parse_statement(p);
        if (!else_branch) return NULL;
    }
    node = ast_if_new(p->ctx, cond, then_branch, else_branch,
                      parser_span_from(p, if_tok));
    if (!node) return parser_oom(p);
    return (AstNode *)node;
}

static AstNode *parse_while_statement(Parser *p, const Token *while_tok) {
    AstNode *cond;
    AstNode *body;
    AstWhile *node;

    if (!parser_expect(p, TOK_LPAREN, "'('")) {
        parser_synchronize(p);
        return NULL;
    }
    cond = parse_expression(p);
    if (!cond) {
        parser_synchronize(p);
        return NULL;
    }
    if (!parser_expect(p, TOK_RPAREN, "')'")) {
        parser_synchronize(p);
        return NULL;
    }
    body = parse_statement(p);
    if (!body) return NULL;
    node = ast_while_new(p->ctx, cond, body, parser_span_from(p, while_tok));
    if (!node) return parser_oom(p);
    return (AstNode *)node;
}

/* 当前 MiniC 不支持、但常被尝试写出的语句，给出明确错误信息。 */
static bool is_unsupported_statement_word(const char *lexeme) {
    static const char *words[] = {
        "return", "break", "continue", "for", "do", "switch", "goto", "print"
    };
    size_t i;
    for (i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        if (strcmp(lexeme, words[i]) == 0) return true;
    }
    return false;
}

static AstNode *parse_assignment(Parser *p) {
    const Token *name = parser_advance(p);  /* IDENTIFIER，调用方已检查 */
    AstNode *value;
    const Token *semi;
    AstAssign *assign;

    if (!parser_check(p, TOK_ASSIGN)) {
        if (is_unsupported_statement_word(name->lexeme)) {
            parser_error_at(p, name, "MiniC 不支持 \"%s\" 语句", name->lexeme);
        } else {
            parser_error_at(p, name,
                            "表达式不能单独作为语句；MiniC 只支持赋值语句（\"%s = ...;\"），"
                            "赋值也不能作为表达式", name->lexeme);
        }
        parser_synchronize(p);
        return NULL;
    }
    parser_advance(p);  /* = */
    value = parse_expression(p);
    if (!value) {
        parser_synchronize(p);
        return NULL;
    }
    if (parser_check(p, TOK_ASSIGN)) {
        parser_error(p, "赋值不是表达式，不允许链式赋值（\"a = b = ...\"）");
        parser_synchronize(p);
        return NULL;
    }
    semi = parser_expect(p, TOK_SEMICOLON, "';'");
    if (!semi) {
        parser_synchronize(p);
        return NULL;
    }
    assign = ast_assign_new(p->ctx, name->lexeme, name->span,
                            value, parser_span_from(p, name));
    if (!assign) return parser_oom(p);
    return (AstNode *)assign;
}

/* builtinStatement = "write_byte" "(" expression ")" ";"
 *                  | "store" "(" expression "," expression ")" ";"
 *                  | "printi" "(" expression ")" ";"
 *                  | "printb" "(" expression ")" ";" */
static AstNode *parse_builtin_statement(Parser *p) {
    const Token *name = parser_advance(p);  /* 名字类别调用方已检查 */
    bool is_write_byte = strcmp(name->lexeme, "write_byte") == 0;
    bool is_store = strcmp(name->lexeme, "store") == 0;
    AstNode *address = NULL;
    AstNode *value = NULL;
    const Token *semi;

    if (!parser_expect(p, TOK_LPAREN, "'('")) {
        parser_synchronize(p);
        return NULL;
    }
    if (is_store) {
        address = parse_expression(p);
        if (!address) {
            parser_synchronize(p);
            return NULL;
        }
        if (!parser_expect(p, TOK_COMMA, "','")) {
            parser_synchronize(p);
            return NULL;
        }
    }
    value = parse_expression(p);
    if (!value) {
        parser_synchronize(p);
        return NULL;
    }
    if (!parser_expect(p, TOK_RPAREN, "')'")) {
        parser_synchronize(p);
        return NULL;
    }
    semi = parser_expect(p, TOK_SEMICOLON, "';'");
    if (!semi) {
        parser_synchronize(p);
        return NULL;
    }

    if (is_write_byte) {
        AstWriteByte *node =
            ast_write_byte_new(p->ctx, value, parser_span_from(p, name));
        if (!node) return parser_oom(p);
        return (AstNode *)node;
    }
    if (is_store) {
        AstStore *node =
            ast_store_new(p->ctx, address, value, parser_span_from(p, name));
        if (!node) return parser_oom(p);
        return (AstNode *)node;
    }
    if (strcmp(name->lexeme, "printi") == 0) {
        AstPrintInt *node =
            ast_print_int_new(p->ctx, value, parser_span_from(p, name));
        if (!node) return parser_oom(p);
        return (AstNode *)node;
    }
    {
        AstPrintBool *node =
            ast_print_bool_new(p->ctx, value, parser_span_from(p, name));
        if (!node) return parser_oom(p);
        return (AstNode *)node;
    }
}

static AstNode *parse_statement(Parser *p) {
    const Token *tok = parser_peek(p);

    switch (tok->kind) {
        case TOK_LBRACE:
            return parse_block(p);
        case TOK_IF: {
            const Token *if_tok = parser_advance(p);
            return parse_if_statement(p, if_tok);
        }
        case TOK_WHILE: {
            const Token *while_tok = parser_advance(p);
            return parse_while_statement(p, while_tok);
        }
        case TOK_SEMICOLON: {
            const Token *semi = parser_advance(p);
            AstEmpty *node = ast_empty_new(p->ctx, semi->span);
            if (!node) return parser_oom(p);
            return (AstNode *)node;
        }
        case TOK_INT:
        case TOK_BOOL:
            /* 声明属于 blockItem，不能直接作为无花括号 if/while 的受控语句 */
            parser_error(p, "声明只能出现在语句块中，不能作为无花括号的 if/while 受控语句");
            return parse_declaration(p);
        case TOK_IDENTIFIER:
            if (is_builtin_statement_start(p))
                return parse_builtin_statement(p);
            return parse_assignment(p);
        default:
            parser_error(p, "不支持的语句形式（遇到 \"%s\"）", tok->lexeme);
            parser_synchronize(p);
            return NULL;
    }
}

/* blockItem = declaration | statement */
static AstNode *parse_block_item(Parser *p) {
    if (parser_check(p, TOK_INT) || parser_check(p, TOK_BOOL)) {
        return parse_declaration(p);
    }
    return parse_statement(p);
}

static AstNode *parse_block(Parser *p) {
    const Token *open = parser_expect(p, TOK_LBRACE, "'{'");
    AstNode **items = NULL;
    size_t count = 0, capacity = 0;
    const Token *close;
    AstBlock *block;

    if (!open) {
        parser_synchronize(p);
        return NULL;
    }

    while (!parser_check(p, TOK_RBRACE) && !parser_check(p, TOK_EOF)) {
        size_t before = p->pos;
        AstNode *item = parse_block_item(p);
        if (item) {
            if (count == capacity) {
                size_t new_cap = capacity == 0 ? 8 : capacity * 2;
                AstNode **new_items = realloc(items, new_cap * sizeof(AstNode *));
                if (!new_items) {
                    free(items);
                    return parser_oom(p);
                }
                items = new_items;
                capacity = new_cap;
            }
            items[count++] = item;
        } else if (p->pos == before) {
            parser_advance(p);  /* 保证前进，避免死循环 */
        }
    }

    close = parser_expect(p, TOK_RBRACE, "'}'");
    if (!close) {
        parser_error(p, "语句块未闭合");
        parser_synchronize(p);
        free(items);
        return NULL;
    }

    if (items && !ast_context_own(p->ctx, items)) {
        free(items);
        return parser_oom(p);
    }
    block = ast_block_new(p->ctx, items, count, parser_span_from(p, open));
    if (!block) {
        /* items 已登记到上下文，随上下文一起释放 */
        return parser_oom(p);
    }
    return (AstNode *)block;
}

/* ------------------------------------------------------------------ */
/* 程序入口                                                             */
/* ------------------------------------------------------------------ */

bool parser_parse(const TokenStream *tokens, AstProgram **out_program,
                  DiagnosticList *diagnostics) {
    Parser p;
    const Token *first;
    const Token *body_open = NULL;
    AstNode *body;
    AstProgram *program;
    SourceSpan span;

    if (!tokens || tokens->count == 0 || !out_program || !diagnostics) {
        return false;
    }
    *out_program = NULL;

    p.ts = tokens;
    p.pos = 0;
    p.diags = diagnostics;
    p.ctx = ast_context_new();
    p.had_error = false;
    if (!p.ctx) return false;

    first = parser_peek(&p);

    /* program = "int" "main" "(" ")" block EOF */
    if (!parser_match(&p, TOK_INT)) {
        parser_error(&p, "程序必须以 \"int main() { ... }\" 开头（遇到 \"%s\"）",
                     first->lexeme);
    }

    if (parser_check(&p, TOK_IDENTIFIER)) {
        const Token *name = parser_peek(&p);
        if (strcmp(name->lexeme, "main") != 0) {
            parser_error_at(&p, name, "程序入口函数必须命名为 \"main\"（遇到 \"%s\"）",
                            name->lexeme);
        }
        parser_advance(&p);
    } else {
        parser_error(&p, "缺少程序入口 \"main\"");
    }

    if (parser_match(&p, TOK_LPAREN)) {
        if (!parser_check(&p, TOK_RPAREN)) {
            parser_error(&p, "main 不接受参数");
            while (!parser_check(&p, TOK_RPAREN) && !parser_check(&p, TOK_EOF)) {
                parser_advance(&p);
            }
        }
        if (!parser_expect(&p, TOK_RPAREN, "')'") && !parser_check(&p, TOK_LBRACE)) {
            ast_context_free(p.ctx);
            return false;
        }
    } else {
        parser_error(&p, "main 之后缺少 '('");
    }

    if (parser_check(&p, TOK_LBRACE)) {
        body_open = parser_peek(&p);
    }
    body = parse_block(&p);
    if (!body) {
        ast_context_free(p.ctx);
        return false;
    }

    if (!parser_check(&p, TOK_EOF)) {
        parser_error(&p, "main 函数体之后不允许出现其他内容（遇到 \"%s\"）",
                     parser_peek(&p)->lexeme);
    }

    span = first->span;
    {
        const Token *last = parser_previous(&p);
        span.length = (last->span.offset + last->span.length) - span.offset;
    }
    (void)body_open;

    program = ast_program_new(p.ctx, (AstBlock *)body, span);
    if (!program) {
        ast_context_free(p.ctx);
        diag_report(diagnostics, DIAG_INTERNAL, first->span, "%s",
                    "内存分配失败：无法创建 AST 根节点");
        return false;
    }

    ast_number_nodes(program);

    if (p.had_error) {
        ast_free_program(program);
        return false;
    }
    *out_program = program;
    return true;
}

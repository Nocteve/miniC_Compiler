#include "minic/token.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void token_stream_init(TokenStream *stream) {
    if (!stream) return;
    stream->tokens = NULL;
    stream->count = 0;
    stream->capacity = 0;
}

void token_stream_free(TokenStream *stream) {
    size_t i;
    if (!stream) return;
    for (i = 0; i < stream->count; i++) {
        free((void *)stream->tokens[i].lexeme);
    }
    free(stream->tokens);
    stream->tokens = NULL;
    stream->count = 0;
    stream->capacity = 0;
}

const char *token_kind_name(TokenKind kind) {
    switch (kind) {
        case TOK_EOF:        return "EOF";
        case TOK_INT:        return "INT";
        case TOK_BOOL:       return "BOOL";
        case TOK_TRUE:       return "TRUE";
        case TOK_FALSE:      return "FALSE";
        case TOK_IF:         return "IF";
        case TOK_ELSE:       return "ELSE";
        case TOK_WHILE:      return "WHILE";
        case TOK_IDENTIFIER: return "IDENTIFIER";
        case TOK_INTEGER:    return "INTEGER";
        case TOK_PLUS:       return "PLUS";
        case TOK_MINUS:      return "MINUS";
        case TOK_STAR:       return "STAR";
        case TOK_SLASH:      return "SLASH";
        case TOK_LT:         return "LT";
        case TOK_GT:         return "GT";
        case TOK_LE:         return "LE";
        case TOK_GE:         return "GE";
        case TOK_EQ:         return "EQ";
        case TOK_NE:         return "NE";
        case TOK_AND:        return "AND";
        case TOK_OR:         return "OR";
        case TOK_NOT:        return "NOT";
        case TOK_ASSIGN:     return "ASSIGN";
        case TOK_LBRACE:     return "LBRACE";
        case TOK_RBRACE:     return "RBRACE";
        case TOK_LPAREN:     return "LPAREN";
        case TOK_RPAREN:     return "RPAREN";
        case TOK_SEMICOLON:  return "SEMICOLON";
        case TOK_COMMA:      return "COMMA";
        case TOK_KIND_COUNT: break;
    }
    return "UNKNOWN";
}

/* ------------------------------------------------------------------ */
/* 词法分析器内部状态：全部字段集中在 Lexer 结构体中，无全局状态。     */
/* ------------------------------------------------------------------ */

typedef struct {
    const SourceFile *source;
    TokenStream *out;
    DiagnosticList *diags;
    size_t pos;          /* 当前字节偏移 */
    uint32_t line;       /* 当前行，从 1 开始 */
    uint32_t column;     /* 当前列，从 1 开始 */
    bool had_error;
} Lexer;

static char lex_cur(const Lexer *lx) {
    return lx->pos < lx->source->length ? lx->source->text[lx->pos] : '\0';
}

static char lex_peek(const Lexer *lx, size_t ahead) {
    return lx->pos + ahead < lx->source->length ? lx->source->text[lx->pos + ahead] : '\0';
}

static char lex_advance(Lexer *lx) {
    char c = lex_cur(lx);
    if (c == '\0') return c;
    lx->pos++;
    if (c == '\n') {
        lx->line++;
        lx->column = 1;
    } else {
        lx->column++;
    }
    return c;
}

static SourceSpan lex_span_from(const Lexer *lx, uint32_t line, uint32_t column, size_t offset) {
    SourceSpan span;
    span.file = lx->source->file_name;
    span.line = line;
    span.column = column;
    span.offset = (uint32_t)offset;
    span.length = (uint32_t)(lx->pos - offset);
    return span;
}

/* 报告词法诊断：先格式化到栈缓冲区，再交由 diag_report 记入列表。 */
static void lex_diag(Lexer *lx, DiagnosticStage stage, SourceSpan span,
                     const char *fmt, ...) {
    char buf[512];
    va_list args;
    va_start(args, fmt);
    vsnprintf(buf, sizeof(buf), fmt, args);
    va_end(args);
    diag_report(lx->diags, stage, span, "%s", buf);
    lx->had_error = true;
}

/* 动态数组追加 Token；分配失败视为内部错误。 */
static bool lex_push_token(Lexer *lx, Token token) {
    TokenStream *ts = lx->out;
    if (ts->count == ts->capacity) {
        size_t new_cap = ts->capacity == 0 ? 64 : ts->capacity * 2;
        Token *new_tokens = realloc(ts->tokens, new_cap * sizeof(Token));
        if (!new_tokens) {
            SourceSpan span = lex_span_from(lx, lx->line, lx->column, lx->pos);
            lex_diag(lx, DIAG_INTERNAL, span, "%s", "内存分配失败：无法扩展 Token 数组");
            return false;
        }
        ts->tokens = new_tokens;
        ts->capacity = new_cap;
    }
    token.id = (uint32_t)ts->count + 1;
    /* 词素独立成副本，保证 NUL 终止且生命周期跟随 Token 流 */
    {
        size_t len = token.span.length;
        char *copy = malloc(len + 1);
        if (!copy) {
            SourceSpan sp = lex_span_from(lx, lx->line, lx->column, lx->pos);
            lex_diag(lx, DIAG_INTERNAL, sp, "%s", "内存分配失败：无法复制词素");
            return false;
        }
        memcpy(copy, token.lexeme, len);
        copy[len] = '\0';
        token.lexeme = copy;
    }
    ts->tokens[ts->count++] = token;
    return true;
}

/* 从当前位置消费一个 Token：调用方已确认 lexeme 范围。 */
static bool lex_emit(Lexer *lx, TokenKind kind, uint32_t line, uint32_t column,
                     size_t offset, bool has_literal, int32_t value) {
    Token token;
    token.id = 0;
    token.kind = kind;
    token.lexeme = lx->source->text + offset;
    token.span = lex_span_from(lx, line, column, offset);
    token.has_literal = has_literal;
    token.int_value = value;
    return lex_push_token(lx, token);
}

typedef struct {
    const char *word;
    TokenKind kind;
} Keyword;

static const Keyword KEYWORDS[] = {
    {"int", TOK_INT},
    {"bool", TOK_BOOL},
    {"true", TOK_TRUE},
    {"false", TOK_FALSE},
    {"if", TOK_IF},
    {"else", TOK_ELSE},
    {"while", TOK_WHILE},
};

#define KEYWORD_COUNT (sizeof(KEYWORDS) / sizeof(KEYWORDS[0]))

static TokenKind keyword_lookup(const char *start, size_t length) {
    size_t i;
    for (i = 0; i < KEYWORD_COUNT; i++) {
        if (strlen(KEYWORDS[i].word) == length && memcmp(KEYWORDS[i].word, start, length) == 0) {
            return KEYWORDS[i].kind;
        }
    }
    return TOK_IDENTIFIER;
}

/* 跳过空白和注释。返回 false 表示遇到未闭合的多行注释（已报告错误）。 */
static bool lex_skip_trivia(Lexer *lx) {
    for (;;) {
        char c = lex_cur(lx);
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            lex_advance(lx);
            continue;
        }
        if (c == '/' && lex_peek(lx, 1) == '/') {
            while (lex_cur(lx) != '\n' && lex_cur(lx) != '\0') {
                lex_advance(lx);
            }
            continue;
        }
        if (c == '/' && lex_peek(lx, 1) == '*') {
            uint32_t start_line = lx->line;
            uint32_t start_col = lx->column;
            size_t start_offset = lx->pos;
            lex_advance(lx);  /* / */
            lex_advance(lx);  /* * */
            while (!(lex_cur(lx) == '*' && lex_peek(lx, 1) == '/')) {
                if (lex_cur(lx) == '\0') {
                    SourceSpan span = lex_span_from(lx, start_line, start_col, start_offset);
                    /* 位置指向注释起点 */
                    span.length = 2;
                    lex_diag(lx, DIAG_LEXER, span, "%s", "多行注释未闭合");
                    return false;
                }
                lex_advance(lx);
            }
            lex_advance(lx);  /* * */
            lex_advance(lx);  /* / */
            continue;
        }
        return true;
    }
}

static void lex_scan_number(Lexer *lx) {
    uint32_t line = lx->line, col = lx->column;
    size_t offset = lx->pos;
    uint64_t value = 0;
    bool overflow = false;

    while (isdigit((unsigned char)lex_cur(lx))) {
        unsigned digit = (unsigned)(lex_cur(lx) - '0');
        if (value > ((uint64_t)2147483647 - digit) / 10) {
            overflow = true;
        } else if (!overflow) {
            value = value * 10 + digit;
        }
        lex_advance(lx);
    }

    if (isalpha((unsigned char)lex_cur(lx)) || lex_cur(lx) == '_') {
        char lexeme_buf[64];
        size_t n;
        SourceSpan span;
        while (isalnum((unsigned char)lex_cur(lx)) || lex_cur(lx) == '_') {
            lex_advance(lx);
        }
        n = lx->pos - offset;
        if (n >= sizeof(lexeme_buf)) n = sizeof(lexeme_buf) - 1;
        memcpy(lexeme_buf, lx->source->text + offset, n);
        lexeme_buf[n] = '\0';
        span = lex_span_from(lx, line, col, offset);
        lex_diag(lx, DIAG_LEXER, span,
                 "非法单词 '%s'：数字常量后不能直接跟标识符字符", lexeme_buf);
        return;
    }

    if (overflow) {
        char lexeme_buf[64];
        size_t n = lx->pos - offset;
        if (n >= sizeof(lexeme_buf)) n = sizeof(lexeme_buf) - 1;
        memcpy(lexeme_buf, lx->source->text + offset, n);
        lexeme_buf[n] = '\0';
        SourceSpan span = lex_span_from(lx, line, col, offset);
        lex_diag(lx, DIAG_LEXER, span, "整数常量超出范围（0..2147483647）：'%s'",
                 lexeme_buf);
    }
    lex_emit(lx, TOK_INTEGER, line, col, offset, true, (int32_t)value);
}

static void lex_scan_identifier(Lexer *lx) {
    uint32_t line = lx->line, col = lx->column;
    size_t offset = lx->pos;
    while (isalnum((unsigned char)lex_cur(lx)) || lex_cur(lx) == '_') {
        lex_advance(lx);
    }
    size_t length = lx->pos - offset;
    TokenKind kind = keyword_lookup(lx->source->text + offset, length);
    lex_emit(lx, kind, line, col, offset, false, 0);
}

/* 扫描一个运算符或界符，最长匹配。返回 false 表示遇到非法字符/运算符。 */
static bool lex_scan_operator(Lexer *lx) {
    uint32_t line = lx->line, col = lx->column;
    size_t offset = lx->pos;
    char c = lex_cur(lx);
    char next = lex_peek(lx, 1);
    TokenKind kind;
    bool two = false;

    switch (c) {
        case '+': kind = TOK_PLUS; break;
        case '*': kind = TOK_STAR; break;
        case '/': kind = TOK_SLASH; break;
        case '(': kind = TOK_LPAREN; break;
        case ')': kind = TOK_RPAREN; break;
        case '{': kind = TOK_LBRACE; break;
        case '}': kind = TOK_RBRACE; break;
        case ';': kind = TOK_SEMICOLON; break;
        case ',': kind = TOK_COMMA; break;
        case '-': kind = TOK_MINUS; break;
        case '<':
            if (next == '=') { kind = TOK_LE; two = true; } else { kind = TOK_LT; }
            break;
        case '>':
            if (next == '=') { kind = TOK_GE; two = true; } else { kind = TOK_GT; }
            break;
        case '=':
            if (next == '=') { kind = TOK_EQ; two = true; } else { kind = TOK_ASSIGN; }
            break;
        case '!':
            if (next == '=') { kind = TOK_NE; two = true; } else { kind = TOK_NOT; }
            break;
        case '&':
            if (next == '&') {
                kind = TOK_AND; two = true;
            } else {
                lex_advance(lx);
                {
                    SourceSpan span = lex_span_from(lx, line, col, offset);
                    lex_diag(lx, DIAG_LEXER, span, "%s",
                             "单个 '&' 不是合法的运算符（应为 '&&'）");
                }
                return false;
            }
            break;
        case '|':
            if (next == '|') {
                kind = TOK_OR; two = true;
            } else {
                lex_advance(lx);
                {
                    SourceSpan span = lex_span_from(lx, line, col, offset);
                    lex_diag(lx, DIAG_LEXER, span, "%s",
                             "单个 '|' 不是合法的运算符（应为 '||'）");
                }
                return false;
            }
            break;
        default: {
            char bad[8];
            size_t n = 0;
            /* 收集该字符的 UTF-8 序列用于报错 */
            do {
                bad[n++] = lex_advance(lx);
            } while (n < sizeof(bad) - 1 && n < 4 &&
                     (((unsigned char)lex_cur(lx)) & 0xC0) == 0x80);
            bad[n] = '\0';
            SourceSpan span = lex_span_from(lx, line, col, offset);
            span.length = (uint32_t)n;
            lex_diag(lx, DIAG_LEXER, span, "非法字符 '%s'，不属于 MiniC 词法", bad);
            return false;
        }
    }

    lex_advance(lx);
    if (two) lex_advance(lx);
    lex_emit(lx, kind, line, col, offset, false, 0);
    return true;
}

bool lexer_scan(const SourceFile *source, TokenStream *out_tokens, DiagnosticList *diagnostics) {
    Lexer lx;

    if (!source || !source->text || !out_tokens || !diagnostics) {
        return false;
    }

    lx.source = source;
    lx.out = out_tokens;
    lx.diags = diagnostics;
    lx.pos = 0;
    lx.line = 1;
    lx.column = 1;
    lx.had_error = false;

    for (;;) {
        lex_skip_trivia(&lx);  /* 未闭合注释已在其中报告，扫描自然停在 EOF */
        if (lex_cur(&lx) == '\0') {
            break;  /* 源码结束 */
        }

        char c = lex_cur(&lx);
        if (isdigit((unsigned char)c)) {
            lex_scan_number(&lx);
        } else if (isalpha((unsigned char)c) || c == '_') {
            lex_scan_identifier(&lx);
        } else {
            lex_scan_operator(&lx);  /* 非法字符已在其中报告并跳过 */
        }
    }

    /* 追加 EOF Token */
    {
        Token eof;
        eof.id = 0;
        eof.kind = TOK_EOF;
        eof.lexeme = "";
        eof.span.file = source->file_name;
        eof.span.line = lx.line;
        eof.span.column = lx.column;
        eof.span.offset = (uint32_t)lx.pos;
        eof.span.length = 0;
        eof.has_literal = false;
        eof.int_value = 0;
        lex_push_token(&lx, eof);
    }

    return !lx.had_error;
}

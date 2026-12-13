#ifndef MINIC_TOKEN_H
#define MINIC_TOKEN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "minic/common.h"
#include "minic/diagnostic.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Token 类别。值从 1 开始递增，TOK_EOF 固定为 0 之外的第一个值
 * 没有意义，这里让 TOK_EOF = 0 便于默认值判断。 */
typedef enum {
    TOK_EOF = 0,

    /* 关键字 */
    TOK_INT,     /* int    */
    TOK_BOOL,    /* bool   */
    TOK_TRUE,    /* true   */
    TOK_FALSE,   /* false  */
    TOK_IF,      /* if     */
    TOK_ELSE,    /* else   */
    TOK_WHILE,   /* while  */

    /* 字面量与标识符 */
    TOK_IDENTIFIER,
    TOK_INTEGER,

    /* 运算符 */
    TOK_PLUS,     /* +  */
    TOK_MINUS,    /* -  */
    TOK_STAR,     /* *  */
    TOK_SLASH,    /* /  */
    TOK_LT,       /* <  */
    TOK_GT,       /* >  */
    TOK_LE,       /* <= */
    TOK_GE,       /* >= */
    TOK_EQ,       /* == */
    TOK_NE,       /* != */
    TOK_AND,      /* && */
    TOK_OR,       /* || */
    TOK_NOT,      /* !  */
    TOK_ASSIGN,   /* =  */

    /* 界符 */
    TOK_LBRACE,   /* { */
    TOK_RBRACE,   /* } */
    TOK_LPAREN,   /* ( */
    TOK_RPAREN,   /* ) */
    TOK_SEMICOLON,/* ; */
    TOK_COMMA,    /* , */

    TOK_KIND_COUNT
} TokenKind;

typedef struct {
    uint32_t id;          /* 从 1 开始的稳定序号 */
    TokenKind kind;       /* Token 类别 */
    const char *lexeme;   /* 原始词素的独立 NUL 终止副本，由 token_stream_free 释放 */
    SourceSpan span;      /* 源位置（行、列从 1 开始，offset 从 0 开始） */
    bool has_literal;     /* 是否为整数字面量携带数值 */
    int32_t int_value;    /* kind == TOK_INTEGER 时的值，范围 0..2147483647 */
} Token;

/* 顺序 Token 容器（动态数组）。lexeme 为各 Token 独立拥有的副本，
 * 由 token_stream_free 释放。 */
typedef struct {
    Token *tokens;
    size_t count;
    size_t capacity;
} TokenStream;

void token_stream_init(TokenStream *stream);
void token_stream_free(TokenStream *stream);

/* 类别英文名称（大写），用于 tokens.json，如 "INT"、"IDENTIFIER"。 */
const char *token_kind_name(TokenKind kind);

/* 词法分析入口。
 *
 * 输入完整源文件，输出包含 EOF Token 的 Token 序列。
 * 出现非法字符、非法运算符、未闭合注释或超范围整数时，在
 * diagnostics 中记录 DIAG_LEXER 诊断并继续扫描以收集更多错误；
 * 此时函数返回 false，调用方不得进入语法分析阶段。
 *
 * 依赖 common.h 的 SourceFile 契约：
 *   source->file_name 文件路径，用于 SourceSpan.file
 *   source->text      完整源码内容，以 '\0' 结尾
 *   source->length    源码字节数（不含结尾 '\0'）
 *
 * 内存说明：Token 数组与词素副本由 lexer 用 malloc 分配，由
 * token_stream_free 释放，不依赖编译内存区；若集成时要求统一由
 * Compilation 内存区分配，只需替换 lex_push_token 中的分配点。
 */
bool lexer_scan(const SourceFile *source,
                TokenStream *out_tokens,
                DiagnosticList *diagnostics);

#ifdef __cplusplus
}
#endif

#endif /* MINIC_TOKEN_H */

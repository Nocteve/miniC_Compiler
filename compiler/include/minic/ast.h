#ifndef MINIC_AST_H
#define MINIC_AST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "minic/common.h"
#include "minic/diagnostic.h"
#include "minic/token.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    AST_PROGRAM = 0,
    AST_BLOCK,
    AST_DECLARATION,
    AST_IF,
    AST_WHILE,
    AST_ASSIGN,
    AST_EMPTY,
    AST_INT_LITERAL,
    AST_BOOL_LITERAL,
    AST_IDENTIFIER,
    AST_UNARY,
    AST_BINARY,
    AST_READ_BYTE,   /* 内建表达式 read_byte()，返回 int */
    AST_LOAD,        /* 内建表达式 load(address)，返回 int */
    AST_WRITE_BYTE,  /* 内建语句 write_byte(expr); */
    AST_STORE,       /* 内建语句 store(address, value); */
    AST_PRINT_INT,   /* 内建语句 printi(expr); */
    AST_PRINT_BOOL,  /* 内建语句 printb(expr); */
    AST_KIND_COUNT
} AstKind;

/* MiniC 只有两种值类型。 */
typedef enum {
    AST_TYPE_INT = 0,
    AST_TYPE_BOOL
} AstType;

typedef enum {
    AST_UNARY_POS = 0,   /* +x，保持值不变 */
    AST_UNARY_NEG,       /* -x */
    AST_UNARY_NOT        /* !x */
} AstUnaryOp;

typedef enum {
    AST_BIN_ADD = 0,     /* +  */
    AST_BIN_SUB,         /* -  */
    AST_BIN_MUL,         /* *  */
    AST_BIN_DIV,         /* /  */
    AST_BIN_LT,          /* <  */
    AST_BIN_GT,          /* >  */
    AST_BIN_LE,          /* <= */
    AST_BIN_GE,          /* >= */
    AST_BIN_EQ,          /* == */
    AST_BIN_NE,          /* != */
    AST_BIN_AND,         /* && */
    AST_BIN_OR           /* || */
} AstBinaryOp;

/* 所有 AST 节点共有的头部，必须位于各具体结构体的第一个成员。 */
typedef struct AstNode {
    AstKind kind;
    uint64_t id;         /* 稳定节点编号，由 ast_number_nodes 前序分配，从 1 开始 */
    SourceSpan span;     /* 节点在源码中的覆盖范围 */
} AstNode;

typedef struct AstContext AstContext;

typedef struct AstProgram AstProgram;
typedef struct AstBlock AstBlock;
typedef struct AstDeclaration AstDeclaration;
typedef struct AstIf AstIf;
typedef struct AstWhile AstWhile;
typedef struct AstAssign AstAssign;
typedef struct AstEmpty AstEmpty;
typedef struct AstIntLiteral AstIntLiteral;
typedef struct AstBoolLiteral AstBoolLiteral;
typedef struct AstIdentifier AstIdentifier;
typedef struct AstUnary AstUnary;
typedef struct AstBinary AstBinary;
typedef struct AstReadByte AstReadByte;
typedef struct AstLoad AstLoad;
typedef struct AstWriteByte AstWriteByte;
typedef struct AstStore AstStore;
typedef struct AstPrintInt AstPrintInt;
typedef struct AstPrintBool AstPrintBool;

/* program = "int" "main" "(" ")" block EOF */
struct AstProgram {
    AstNode base;
    AstBlock *body;
    AstContext *context;  /* 整棵树的内存上下文，ast_free_program 使用 */
};

/* block = "{" { blockItem } "}"；语句块记录作用域所需的树结构，
 * 作用域编号由语义阶段分配。items 为 AstNode* 数组，元素为
 * AstDeclaration 或语句节点，按源代码顺序排列。 */
struct AstBlock {
    AstNode base;
    AstNode **items;
    size_t count;
};

/* declaration = type IDENTIFIER [ "=" expression ] ";" */
struct AstDeclaration {
    AstNode base;
    AstType type;
    const char *name;      /* 指向词素副本的变量名 */
    SourceSpan name_span;  /* 变量名本身的位置 */
    AstNode *init;         /* 初始化表达式；无初始化为 NULL */
};

/* ifStatement = "if" "(" expression ")" statement [ "else" statement ] */
struct AstIf {
    AstNode base;
    AstNode *cond;
    AstNode *then_branch;
    AstNode *else_branch;  /* 无 else 时为 NULL */
};

/* whileStatement = "while" "(" expression ")" statement */
struct AstWhile {
    AstNode base;
    AstNode *cond;
    AstNode *body;
};

/* assignmentStatement = IDENTIFIER "=" expression ";" */
struct AstAssign {
    AstNode base;
    const char *name;      /* 指向词素副本的目标变量名 */
    SourceSpan name_span;
    AstNode *value;
};

/* emptyStatement = ";" */
struct AstEmpty {
    AstNode base;
};

struct AstIntLiteral {
    AstNode base;
    int32_t value;         /* 0..2147483647，负号是一元运算符 */
};

struct AstBoolLiteral {
    AstNode base;
    bool value;
};

struct AstIdentifier {
    AstNode base;
    const char *name;      /* 指向词素副本的名字，符号绑定由语义阶段完成 */
    SourceSpan name_span;
};

struct AstUnary {
    AstNode base;
    AstUnaryOp op;
    AstNode *operand;      /* 一元运算符右结合 */
};

struct AstBinary {
    AstNode base;
    AstBinaryOp op;        /* 二元运算符左结合，优先级由解析分层体现 */
    AstNode *lhs;
    AstNode *rhs;
};

/* 内建表达式 read_byte()：从标准输入读取一个字节，返回 int（0..255，
 * 输入结束返回 -1）。无子表达式。 */
struct AstReadByte {
    AstNode base;
};

/* 内建表达式 load(address)：按 32 位字地址读取内存，返回 int。
 * address 为 int 表达式。 */
struct AstLoad {
    AstNode base;
    AstNode *address;
};

/* 内建语句 write_byte(expr);：把 expr 的低 8 位写到标准输出。
 * 取值范围与运行时错误由虚拟机检查。value 为 int 表达式。 */
struct AstWriteByte {
    AstNode base;
    AstNode *value;
};

/* 内建语句 store(address, value);：按 32 位字地址写入内存。
 * address、value 均为 int 表达式。 */
struct AstStore {
    AstNode base;
    AstNode *address;
    AstNode *value;
};

/* 内建语句 printi(expr);：以十进制形式输出整数。value 为 int 表达式。 */
struct AstPrintInt {
    AstNode base;
    AstNode *value;
};

/* 内建语句 printb(expr);：输出 true / false。value 为 bool 表达式。 */
struct AstPrintBool {
    AstNode base;
    AstNode *value;
};

/* AST 内存上下文：节点编号计数器和统一节点存储。
 * 不使用任何全局状态；一次编译对应一个上下文，
 * ast_free_program 一次性释放整棵树。 */
AstContext *ast_context_new(void);
void ast_context_free(AstContext *ctx);

/* 把一块由调用方分配的内存登记到上下文，由 ast_context_free 统一释放。
 * 用于语法分析器中动态增长的子节点数组等。登记失败返回 false。 */
bool ast_context_own(AstContext *ctx, void *ptr);

/* 构造节点。name 等字符串不复制，指向调用方保活的字符串
 * （通常是 Token 词素副本，其生命周期须覆盖 AST 使用期）。 */
AstProgram    *ast_program_new(AstContext *ctx, AstBlock *body, SourceSpan span);
AstBlock      *ast_block_new(AstContext *ctx, AstNode **items, size_t count, SourceSpan span);
AstDeclaration *ast_declaration_new(AstContext *ctx, AstType type, const char *name,
                                    SourceSpan name_span, AstNode *init, SourceSpan span);
AstIf         *ast_if_new(AstContext *ctx, AstNode *cond, AstNode *then_branch,
                          AstNode *else_branch, SourceSpan span);
AstWhile      *ast_while_new(AstContext *ctx, AstNode *cond, AstNode *body, SourceSpan span);
AstAssign     *ast_assign_new(AstContext *ctx, const char *name, SourceSpan name_span,
                              AstNode *value, SourceSpan span);
AstEmpty      *ast_empty_new(AstContext *ctx, SourceSpan span);
AstIntLiteral *ast_int_literal_new(AstContext *ctx, int32_t value, SourceSpan span);
AstBoolLiteral *ast_bool_literal_new(AstContext *ctx, bool value, SourceSpan span);
AstIdentifier *ast_identifier_new(AstContext *ctx, const char *name, SourceSpan name_span,
                                  SourceSpan span);
AstUnary      *ast_unary_new(AstContext *ctx, AstUnaryOp op, AstNode *operand, SourceSpan span);
AstBinary     *ast_binary_new(AstContext *ctx, AstBinaryOp op, AstNode *lhs, AstNode *rhs,
                              SourceSpan span);
AstReadByte   *ast_read_byte_new(AstContext *ctx, SourceSpan span);
AstLoad       *ast_load_new(AstContext *ctx, AstNode *address, SourceSpan span);
AstWriteByte  *ast_write_byte_new(AstContext *ctx, AstNode *value, SourceSpan span);
AstStore      *ast_store_new(AstContext *ctx, AstNode *address, AstNode *value,
                             SourceSpan span);
AstPrintInt   *ast_print_int_new(AstContext *ctx, AstNode *value, SourceSpan span);
AstPrintBool  *ast_print_bool_new(AstContext *ctx, AstNode *value, SourceSpan span);

/* 前序遍历整棵树，从 1 开始重新分配稳定节点编号。
 * 语法分析成功后由 parser 调用；对同一源码多次解析得到的编号一致。 */
void ast_number_nodes(AstProgram *program);

/* 释放整棵 AST（连同其 AstContext 与所有节点）。 */
void ast_free_program(AstProgram *program);

/* 各类别的英文名称，用于 ast.json，如 "Program"、"BinaryExpr"。 */
const char *ast_kind_name(AstKind kind);
const char *ast_type_name(AstType type);
/* 运算符源文本符号，如 "+"、"&&"、"!"（一元正号也返回 "+"）。 */
const char *ast_unary_op_symbol(AstUnaryOp op);
const char *ast_binary_op_symbol(AstBinaryOp op);

/* 递归下降语法分析入口。
 *
 * 输入 lexer_scan 产生的 Token 序列（含 EOF），输出 program 指向的
 * AST；AST 节点编号已由 ast_number_nodes 前序分配。
 * 语法错误记录为 DIAG_PARSER 诊断；采用恐慌模式恢复（跳到下一个
 * 分号、语句边界或 "}"）以收集更多错误。存在任何语法错误时返回
 * false 且 *out_program 为 NULL。
 * 规格第 5 章列出的不支持结构（return、for、数组下标等）
 * 在此阶段被拒绝并给出明确错误。 */
bool parser_parse(const TokenStream *tokens,
                  AstProgram **out_program,
                  DiagnosticList *diagnostics);

#ifdef __cplusplus
}
#endif

#endif /* MINIC_AST_H */

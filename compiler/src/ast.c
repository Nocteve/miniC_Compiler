#include "minic/ast.h"

#include <stdlib.h>
#include <string.h>

/* AST 内存上下文：集中登记本次编译分配的所有节点和节点数组，
 * ast_context_free 一次性释放，避免零散 free。 */
struct AstContext {
    void **blocks;      /* 已分配内存块指针数组 */
    size_t count;
    size_t capacity;
};

static void *ast_ctx_alloc(AstContext *ctx, size_t size) {
    void *ptr;
    if (!ctx) return NULL;
    ptr = calloc(1, size);
    if (!ptr) return NULL;
    if (!ast_context_own(ctx, ptr)) {
        free(ptr);
        return NULL;
    }
    return ptr;
}

AstContext *ast_context_new(void) {
    AstContext *ctx = calloc(1, sizeof(AstContext));
    return ctx;
}

bool ast_context_own(AstContext *ctx, void *ptr) {
    if (!ctx || !ptr) return false;
    if (ctx->count == ctx->capacity) {
        size_t new_cap = ctx->capacity == 0 ? 64 : ctx->capacity * 2;
        void **new_blocks = realloc(ctx->blocks, new_cap * sizeof(void *));
        if (!new_blocks) return false;
        ctx->blocks = new_blocks;
        ctx->capacity = new_cap;
    }
    ctx->blocks[ctx->count++] = ptr;
    return true;
}

void ast_context_free(AstContext *ctx) {
    size_t i;
    if (!ctx) return;
    for (i = 0; i < ctx->count; i++) {
        free(ctx->blocks[i]);
    }
    free(ctx->blocks);
    free(ctx);
}

/* ------------------------------------------------------------------ */
/* 构造函数                                                              */
/* ------------------------------------------------------------------ */

AstProgram *ast_program_new(AstContext *ctx, AstBlock *body, SourceSpan span) {
    AstProgram *node = ast_ctx_alloc(ctx, sizeof(AstProgram));
    if (!node) return NULL;
    node->base.kind = AST_PROGRAM;
    node->base.span = span;
    node->body = body;
    node->context = ctx;
    return node;
}

AstBlock *ast_block_new(AstContext *ctx, AstNode **items, size_t count, SourceSpan span) {
    AstBlock *node = ast_ctx_alloc(ctx, sizeof(AstBlock));
    if (!node) return NULL;
    node->base.kind = AST_BLOCK;
    node->base.span = span;
    node->items = items;
    node->count = count;
    return node;
}

AstDeclaration *ast_declaration_new(AstContext *ctx, AstType type, const char *name,
                                    SourceSpan name_span, AstNode *init, SourceSpan span) {
    AstDeclaration *node = ast_ctx_alloc(ctx, sizeof(AstDeclaration));
    if (!node) return NULL;
    node->base.kind = AST_DECLARATION;
    node->base.span = span;
    node->type = type;
    node->name = name;
    node->name_span = name_span;
    node->init = init;
    return node;
}

AstIf *ast_if_new(AstContext *ctx, AstNode *cond, AstNode *then_branch,
                  AstNode *else_branch, SourceSpan span) {
    AstIf *node = ast_ctx_alloc(ctx, sizeof(AstIf));
    if (!node) return NULL;
    node->base.kind = AST_IF;
    node->base.span = span;
    node->cond = cond;
    node->then_branch = then_branch;
    node->else_branch = else_branch;
    return node;
}

AstWhile *ast_while_new(AstContext *ctx, AstNode *cond, AstNode *body, SourceSpan span) {
    AstWhile *node = ast_ctx_alloc(ctx, sizeof(AstWhile));
    if (!node) return NULL;
    node->base.kind = AST_WHILE;
    node->base.span = span;
    node->cond = cond;
    node->body = body;
    return node;
}

AstAssign *ast_assign_new(AstContext *ctx, const char *name, SourceSpan name_span,
                          AstNode *value, SourceSpan span) {
    AstAssign *node = ast_ctx_alloc(ctx, sizeof(AstAssign));
    if (!node) return NULL;
    node->base.kind = AST_ASSIGN;
    node->base.span = span;
    node->name = name;
    node->name_span = name_span;
    node->value = value;
    return node;
}

AstEmpty *ast_empty_new(AstContext *ctx, SourceSpan span) {
    AstEmpty *node = ast_ctx_alloc(ctx, sizeof(AstEmpty));
    if (!node) return NULL;
    node->base.kind = AST_EMPTY;
    node->base.span = span;
    return node;
}

AstIntLiteral *ast_int_literal_new(AstContext *ctx, int32_t value, SourceSpan span) {
    AstIntLiteral *node = ast_ctx_alloc(ctx, sizeof(AstIntLiteral));
    if (!node) return NULL;
    node->base.kind = AST_INT_LITERAL;
    node->base.span = span;
    node->value = value;
    return node;
}

AstBoolLiteral *ast_bool_literal_new(AstContext *ctx, bool value, SourceSpan span) {
    AstBoolLiteral *node = ast_ctx_alloc(ctx, sizeof(AstBoolLiteral));
    if (!node) return NULL;
    node->base.kind = AST_BOOL_LITERAL;
    node->base.span = span;
    node->value = value;
    return node;
}

AstIdentifier *ast_identifier_new(AstContext *ctx, const char *name, SourceSpan name_span,
                                  SourceSpan span) {
    AstIdentifier *node = ast_ctx_alloc(ctx, sizeof(AstIdentifier));
    if (!node) return NULL;
    node->base.kind = AST_IDENTIFIER;
    node->base.span = span;
    node->name = name;
    node->name_span = name_span;
    return node;
}

AstUnary *ast_unary_new(AstContext *ctx, AstUnaryOp op, AstNode *operand, SourceSpan span) {
    AstUnary *node = ast_ctx_alloc(ctx, sizeof(AstUnary));
    if (!node) return NULL;
    node->base.kind = AST_UNARY;
    node->base.span = span;
    node->op = op;
    node->operand = operand;
    return node;
}

AstBinary *ast_binary_new(AstContext *ctx, AstBinaryOp op, AstNode *lhs, AstNode *rhs,
                          SourceSpan span) {
    AstBinary *node = ast_ctx_alloc(ctx, sizeof(AstBinary));
    if (!node) return NULL;
    node->base.kind = AST_BINARY;
    node->base.span = span;
    node->op = op;
    node->lhs = lhs;
    node->rhs = rhs;
    return node;
}

AstReadByte *ast_read_byte_new(AstContext *ctx, SourceSpan span) {
    AstReadByte *node = ast_ctx_alloc(ctx, sizeof(AstReadByte));
    if (!node) return NULL;
    node->base.kind = AST_READ_BYTE;
    node->base.span = span;
    return node;
}

AstLoad *ast_load_new(AstContext *ctx, AstNode *address, SourceSpan span) {
    AstLoad *node = ast_ctx_alloc(ctx, sizeof(AstLoad));
    if (!node) return NULL;
    node->base.kind = AST_LOAD;
    node->base.span = span;
    node->address = address;
    return node;
}

AstWriteByte *ast_write_byte_new(AstContext *ctx, AstNode *value, SourceSpan span) {
    AstWriteByte *node = ast_ctx_alloc(ctx, sizeof(AstWriteByte));
    if (!node) return NULL;
    node->base.kind = AST_WRITE_BYTE;
    node->base.span = span;
    node->value = value;
    return node;
}

AstStore *ast_store_new(AstContext *ctx, AstNode *address, AstNode *value,
                        SourceSpan span) {
    AstStore *node = ast_ctx_alloc(ctx, sizeof(AstStore));
    if (!node) return NULL;
    node->base.kind = AST_STORE;
    node->base.span = span;
    node->address = address;
    node->value = value;
    return node;
}

AstPrintInt *ast_print_int_new(AstContext *ctx, AstNode *value, SourceSpan span) {
    AstPrintInt *node = ast_ctx_alloc(ctx, sizeof(AstPrintInt));
    if (!node) return NULL;
    node->base.kind = AST_PRINT_INT;
    node->base.span = span;
    node->value = value;
    return node;
}

AstPrintBool *ast_print_bool_new(AstContext *ctx, AstNode *value, SourceSpan span) {
    AstPrintBool *node = ast_ctx_alloc(ctx, sizeof(AstPrintBool));
    if (!node) return NULL;
    node->base.kind = AST_PRINT_BOOL;
    node->base.span = span;
    node->value = value;
    return node;
}

/* ------------------------------------------------------------------ */
/* 稳定节点编号：前序遍历，从 1 开始                                      */
/* ------------------------------------------------------------------ */

typedef struct {
    uint64_t next;
} Numbering;

static void number_expr(Numbering *num, AstNode *node) {
    if (!node) return;
    node->id = num->next++;
    switch (node->kind) {
        case AST_UNARY:
            number_expr(num, ((AstUnary *)node)->operand);
            break;
        case AST_BINARY:
            number_expr(num, ((AstBinary *)node)->lhs);
            number_expr(num, ((AstBinary *)node)->rhs);
            break;
        case AST_LOAD:
            number_expr(num, ((AstLoad *)node)->address);
            break;
        case AST_INT_LITERAL:
        case AST_BOOL_LITERAL:
        case AST_IDENTIFIER:
        case AST_READ_BYTE:
            break;
        default:
            break;
    }
}

static void number_stmt(Numbering *num, AstNode *node) {
    if (!node) return;
    node->id = num->next++;
    switch (node->kind) {
        case AST_BLOCK: {
            AstBlock *block = (AstBlock *)node;
            size_t i;
            for (i = 0; i < block->count; i++) {
                number_stmt(num, block->items[i]);
            }
            break;
        }
        case AST_DECLARATION:
            number_expr(num, ((AstDeclaration *)node)->init);
            break;
        case AST_IF: {
            AstIf *iff = (AstIf *)node;
            number_expr(num, iff->cond);
            number_stmt(num, iff->then_branch);
            number_stmt(num, iff->else_branch);
            break;
        }
        case AST_WHILE: {
            AstWhile *wh = (AstWhile *)node;
            number_expr(num, wh->cond);
            number_stmt(num, wh->body);
            break;
        }
        case AST_ASSIGN:
            number_expr(num, ((AstAssign *)node)->value);
            break;
        case AST_WRITE_BYTE:
            number_expr(num, ((AstWriteByte *)node)->value);
            break;
        case AST_STORE:
            number_expr(num, ((AstStore *)node)->address);
            number_expr(num, ((AstStore *)node)->value);
            break;
        case AST_PRINT_INT:
            number_expr(num, ((AstPrintInt *)node)->value);
            break;
        case AST_PRINT_BOOL:
            number_expr(num, ((AstPrintBool *)node)->value);
            break;
        case AST_EMPTY:
        case AST_INT_LITERAL:
        case AST_BOOL_LITERAL:
        case AST_IDENTIFIER:
        case AST_UNARY:
        case AST_BINARY:
        case AST_READ_BYTE:
        case AST_LOAD:
        case AST_KIND_COUNT:
            break;
        case AST_PROGRAM:
            break;
    }
}

void ast_number_nodes(AstProgram *program) {
    Numbering num;
    if (!program) return;
    num.next = 1;
    program->base.id = num.next++;
    number_stmt(&num, (AstNode *)program->body);
}

void ast_free_program(AstProgram *program) {
    if (!program) return;
    /* 上下文登记了全部节点和数组，整棵树随上下文一次性释放 */
    ast_context_free(program->context);
}

/* ------------------------------------------------------------------ */
/* 名称与符号                                                            */
/* ------------------------------------------------------------------ */

const char *ast_kind_name(AstKind kind) {
    switch (kind) {
        case AST_PROGRAM:      return "Program";
        case AST_BLOCK:        return "Block";
        case AST_DECLARATION:  return "Declaration";
        case AST_IF:           return "If";
        case AST_WHILE:        return "While";
        case AST_ASSIGN:       return "Assign";
        case AST_EMPTY:        return "Empty";
        case AST_INT_LITERAL:  return "IntLiteral";
        case AST_BOOL_LITERAL: return "BoolLiteral";
        case AST_IDENTIFIER:   return "Identifier";
        case AST_UNARY:        return "UnaryExpr";
        case AST_BINARY:       return "BinaryExpr";
        case AST_READ_BYTE:    return "ReadByte";
        case AST_LOAD:         return "Load";
        case AST_WRITE_BYTE:   return "WriteByte";
        case AST_STORE:        return "Store";
        case AST_PRINT_INT:    return "PrintInt";
        case AST_PRINT_BOOL:   return "PrintBool";
        case AST_KIND_COUNT:   break;
    }
    return "Unknown";
}

const char *ast_type_name(AstType type) {
    switch (type) {
        case AST_TYPE_INT:  return "int";
        case AST_TYPE_BOOL: return "bool";
    }
    return "unknown";
}

const char *ast_unary_op_symbol(AstUnaryOp op) {
    switch (op) {
        case AST_UNARY_POS: return "+";
        case AST_UNARY_NEG: return "-";
        case AST_UNARY_NOT: return "!";
    }
    return "?";
}

const char *ast_binary_op_symbol(AstBinaryOp op) {
    switch (op) {
        case AST_BIN_ADD: return "+";
        case AST_BIN_SUB: return "-";
        case AST_BIN_MUL: return "*";
        case AST_BIN_DIV: return "/";
        case AST_BIN_LT:  return "<";
        case AST_BIN_GT:  return ">";
        case AST_BIN_LE:  return "<=";
        case AST_BIN_GE:  return ">=";
        case AST_BIN_EQ:  return "==";
        case AST_BIN_NE:  return "!=";
        case AST_BIN_AND: return "&&";
        case AST_BIN_OR:  return "||";
    }
    return "?";
}

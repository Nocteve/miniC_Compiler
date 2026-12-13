/*
 * MiniC 语义分析实现。
 *
 * 遍历 AstProgram，建立符号表与作用域树，检查《MiniC 语言规格说明书》
 * 第 6 章的全部静态语义规则：
 * - int / bool 严格类型，无隐式转换（6.1、6.2）；
 * - 声明初始化与赋值类型一致（6.3）；
 * - if / while 条件必须是 bool（6.4）；
 * - 声明后可见、同域重复声明报错、内层遮蔽、逐层向外查找（6.5）；
 * - 初始化表达式在引入新变量之前求值，绑定外层同名变量（6.6）；
 * - 每个变量引用绑定唯一 symbol_id（6.7）；
 * - 内建表达式的类型规则：read_byte() 与 load(address) 为 int，
 *   load/store 的地址为 int；write_byte/printi 参数为 int、
 *   printb 参数为 bool。
 *
 * 标注写进 SemanticInfo 按节点 id 索引的数组（AST 节点结构
 * 未预留标注字段；如需直接在 AST 上标注，可在 AstNode 头部增加
 * expr_type / symbol_id / scope_id 字段后同步 annotate()）。
 *
 * 错误恢复策略：表达式类型错误后该子表达式记为 MINIC_TYPE_INVALID，
 * 不再向上传播级联错误；声明重复时不登记新符号，后续引用继续绑定
 * 外层可见声明；赋值目标未声明时仍检查右侧表达式，以便收集更多错误。
 */
#include "minic/semantic.h"

#include <string.h>

typedef struct {
    Compilation *compilation;
    SymbolTable *symbols;
    DiagnosticList *diagnostics;
    SemanticInfo *info;
    bool oom; /* 内存分配失败时置位并尽早返回 */
} SemContext;

static MinicType check_expression(SemContext *ctx, AstNode *node, ScopeId scope);
static void check_statement(SemContext *ctx, AstNode *node, ScopeId scope);

static void report_internal(SemContext *ctx, SourceSpan span, const char *message)
{
    if (!ctx->oom) {
        ctx->oom = true;
        diag_report(ctx->diagnostics, DIAG_INTERNAL, span, "%s", message);
    }
}

/* 把推导类型 / 符号绑定 / 作用域标注记入 SemanticInfo（按节点 id 索引）。 */
static void annotate(SemContext *ctx, const AstNode *node,
                     MinicType type, SymbolId symbol, ScopeId scope)
{
    uint64_t id = node->id;

    if (id < ctx->info->node_count) {
        ctx->info->node_types[id] = type;
        ctx->info->node_symbols[id] = symbol;
        ctx->info->node_scopes[id] = scope;
    }
}

static void mark_scope(SemContext *ctx, const AstNode *node, ScopeId scope)
{
    annotate(ctx, node, MINIC_TYPE_INVALID, 0, scope);
}

static uint64_t max_node_id(const AstNode *node)
{
    uint64_t max = node->id;
    size_t i;

    switch (node->kind) {
    case AST_PROGRAM: {
        const AstProgram *program = (const AstProgram *)node;
        if (program->body != NULL) {
            uint64_t child = max_node_id(&program->body->base);
            if (child > max) {
                max = child;
            }
        }
        break;
    }
    case AST_BLOCK:
        for (i = 0; i < ((const AstBlock *)node)->count; ++i) {
            uint64_t child = max_node_id(((const AstBlock *)node)->items[i]);
            if (child > max) {
                max = child;
            }
        }
        break;
    case AST_DECLARATION: {
        const AstDeclaration *decl = (const AstDeclaration *)node;
        if (decl->init != NULL) {
            uint64_t child = max_node_id(decl->init);
            if (child > max) {
                max = child;
            }
        }
        break;
    }
    case AST_IF: {
        const AstIf *if_stmt = (const AstIf *)node;
        uint64_t child = max_node_id(if_stmt->cond);
        if (child > max) {
            max = child;
        }
        if (if_stmt->then_branch != NULL) {
            child = max_node_id(if_stmt->then_branch);
            if (child > max) {
                max = child;
            }
        }
        if (if_stmt->else_branch != NULL) {
            child = max_node_id(if_stmt->else_branch);
            if (child > max) {
                max = child;
            }
        }
        break;
    }
    case AST_WHILE: {
        const AstWhile *while_stmt = (const AstWhile *)node;
        uint64_t child = max_node_id(while_stmt->cond);
        if (child > max) {
            max = child;
        }
        if (while_stmt->body != NULL) {
            child = max_node_id(while_stmt->body);
            if (child > max) {
                max = child;
            }
        }
        break;
    }
    case AST_ASSIGN: {
        uint64_t child = max_node_id(((const AstAssign *)node)->value);
        if (child > max) {
            max = child;
        }
        break;
    }
    case AST_UNARY: {
        uint64_t child = max_node_id(((const AstUnary *)node)->operand);
        if (child > max) {
            max = child;
        }
        break;
    }
    case AST_BINARY: {
        const AstBinary *binary = (const AstBinary *)node;
        uint64_t left = max_node_id(binary->lhs);
        uint64_t right = max_node_id(binary->rhs);
        if (left > max) {
            max = left;
        }
        if (right > max) {
            max = right;
        }
        break;
    }
    case AST_LOAD: {
        uint64_t child = max_node_id(((const AstLoad *)node)->address);
        if (child > max) {
            max = child;
        }
        break;
    }
    case AST_WRITE_BYTE:
    case AST_PRINT_INT:
    case AST_PRINT_BOOL: {
        uint64_t child = max_node_id(((const AstPrintInt *)node)->value);
        if (child > max) {
            max = child;
        }
        break;
    }
    case AST_STORE: {
        const AstStore *store = (const AstStore *)node;
        uint64_t addr = max_node_id(store->address);
        uint64_t value = max_node_id(store->value);
        if (addr > max) {
            max = addr;
        }
        if (value > max) {
            max = value;
        }
        break;
    }
    default:
        break;
    }
    return max;
}

static MinicType ast_type_to_minic(AstType type)
{
    return type == AST_TYPE_BOOL ? MINIC_TYPE_BOOL : MINIC_TYPE_INT;
}

static MinicType check_binary(SemContext *ctx, AstBinary *node, ScopeId scope)
{
    MinicType left = check_expression(ctx, node->lhs, scope);
    MinicType right = check_expression(ctx, node->rhs, scope);

    if (left == MINIC_TYPE_INVALID || right == MINIC_TYPE_INVALID) {
        return MINIC_TYPE_INVALID;
    }
    switch (node->op) {
    case AST_BIN_ADD:
    case AST_BIN_SUB:
    case AST_BIN_MUL:
    case AST_BIN_DIV:
        if (left != MINIC_TYPE_INT || right != MINIC_TYPE_INT) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, node->base.span,
                        "算术运算的操作数必须是 int 类型");
            return MINIC_TYPE_INVALID;
        }
        return MINIC_TYPE_INT;
    case AST_BIN_LT:
    case AST_BIN_GT:
    case AST_BIN_LE:
    case AST_BIN_GE:
        if (left != MINIC_TYPE_INT || right != MINIC_TYPE_INT) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, node->base.span,
                        "关系运算的操作数必须是 int 类型");
            return MINIC_TYPE_INVALID;
        }
        return MINIC_TYPE_BOOL;
    case AST_BIN_EQ:
    case AST_BIN_NE:
        if (left != right) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, node->base.span,
                        "相等运算的两个操作数类型必须相同");
            return MINIC_TYPE_INVALID;
        }
        return MINIC_TYPE_BOOL;
    case AST_BIN_AND:
    case AST_BIN_OR:
        if (left != MINIC_TYPE_BOOL || right != MINIC_TYPE_BOOL) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, node->base.span,
                        "逻辑运算的操作数必须是 bool 类型");
            return MINIC_TYPE_INVALID;
        }
        return MINIC_TYPE_BOOL;
    default:
        report_internal(ctx, node->base.span, "未知二元运算符");
        return MINIC_TYPE_INVALID;
    }
}

static MinicType check_expression(SemContext *ctx, AstNode *node, ScopeId scope)
{
    MinicType type = MINIC_TYPE_INVALID;
    SymbolId symbol = 0;

    if (node == NULL || ctx->oom) {
        return MINIC_TYPE_INVALID;
    }
    switch (node->kind) {
    case AST_INT_LITERAL:
        type = MINIC_TYPE_INT;
        break;
    case AST_BOOL_LITERAL:
        type = MINIC_TYPE_BOOL;
        break;
    case AST_IDENTIFIER: {
        AstIdentifier *identifier = (AstIdentifier *)node;
        symbol = symbol_lookup(ctx->symbols, scope, identifier->name);
        if (symbol == 0) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, identifier->name_span,
                        "变量 %s 未声明", identifier->name);
        } else {
            type = symbol_get(ctx->symbols, symbol)->type;
        }
        break;
    }
    case AST_UNARY: {
        AstUnary *unary = (AstUnary *)node;
        MinicType operand = check_expression(ctx, unary->operand, scope);

        if (operand == MINIC_TYPE_INVALID) {
            break;
        }
        if (unary->op == AST_UNARY_NOT) {
            if (operand != MINIC_TYPE_BOOL) {
                diag_report(ctx->diagnostics, DIAG_SEMANTIC,
                            unary->operand->span, "操作数必须是 bool 类型");
                break;
            }
            type = MINIC_TYPE_BOOL;
        } else { /* AST_UNARY_POS / AST_UNARY_NEG */
            if (operand != MINIC_TYPE_INT) {
                diag_report(ctx->diagnostics, DIAG_SEMANTIC,
                            unary->operand->span, "操作数必须是 int 类型");
                break;
            }
            type = MINIC_TYPE_INT;
        }
        break;
    }
    case AST_BINARY:
        type = check_binary(ctx, (AstBinary *)node, scope);
        break;
    case AST_READ_BYTE:
        type = MINIC_TYPE_INT;
        break;
    case AST_LOAD: {
        AstLoad *load = (AstLoad *)node;
        MinicType address = check_expression(ctx, load->address, scope);

        if (address == MINIC_TYPE_INVALID) {
            break;
        }
        if (address != MINIC_TYPE_INT) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, load->address->span,
                        "load 的地址必须是 int 类型");
            break;
        }
        type = MINIC_TYPE_INT;
        break;
    }
    default:
        diag_report(ctx->diagnostics, DIAG_INTERNAL, node->span,
                    "表达式位置出现非法节点");
        break;
    }
    annotate(ctx, node, type, symbol, scope);
    return type;
}

/* 变量声明：先检查初始化表达式（绑定外层），再登记新符号（规格 6.6）。 */
static void check_declaration(SemContext *ctx, AstDeclaration *node,
                              ScopeId scope, bool is_root_block)
{
    MinicType init_type = MINIC_TYPE_INVALID;
    MinicType declared_type = ast_type_to_minic(node->type);
    SymbolId symbol = 0;

    if (ctx->oom) {
        return;
    }
    if (node->init != NULL) {
        init_type = check_expression(ctx, node->init, scope);
    }
    {
        SymbolDeclareResult result = symbol_declare(
            ctx->symbols, ctx->compilation, scope, node->name, declared_type,
            node->name_span, is_root_block, &symbol);
        if (result == SYMBOL_DECLARE_DUPLICATE) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, node->name_span,
                        "变量 %s 重复声明", node->name);
            symbol = 0;
        }
    }
    if (symbol != 0 && init_type != MINIC_TYPE_INVALID &&
        init_type != declared_type) {
        diag_report(ctx->diagnostics, DIAG_SEMANTIC, node->init->span,
                    "初始化表达式类型错误：期望 %s，得到 %s",
                    minic_type_name(declared_type), minic_type_name(init_type));
    }
    annotate(ctx, &node->base, MINIC_TYPE_INVALID, symbol, scope);
}

static void check_block_items(SemContext *ctx, AstBlock *block,
                              ScopeId scope, bool is_root_block)
{
    size_t i;

    for (i = 0; i < block->count && !ctx->oom; ++i) {
        AstNode *item = block->items[i];
        if (item->kind == AST_DECLARATION) {
            check_declaration(ctx, (AstDeclaration *)item, scope, is_root_block);
        } else {
            check_statement(ctx, item, scope);
        }
    }
}

static void check_statement(SemContext *ctx, AstNode *node, ScopeId scope)
{
    if (node == NULL || ctx->oom) {
        return;
    }
    switch (node->kind) {
    case AST_BLOCK: {
        ScopeId inner = symbol_add_scope(ctx->symbols, ctx->compilation, scope);
        if (inner == 0) {
            report_internal(ctx, node->span, "内存分配失败");
            return;
        }
        annotate(ctx, node, MINIC_TYPE_INVALID, 0, inner);
        check_block_items(ctx, (AstBlock *)node, inner, false);
        break;
    }
    case AST_IF: {
        AstIf *if_stmt = (AstIf *)node;
        MinicType condition = check_expression(ctx, if_stmt->cond, scope);

        mark_scope(ctx, node, scope);
        if (condition != MINIC_TYPE_INVALID && condition != MINIC_TYPE_BOOL) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, if_stmt->cond->span,
                        "if 条件表达式必须是 bool 类型");
        }
        check_statement(ctx, if_stmt->then_branch, scope);
        if (if_stmt->else_branch != NULL) {
            check_statement(ctx, if_stmt->else_branch, scope);
        }
        break;
    }
    case AST_WHILE: {
        AstWhile *while_stmt = (AstWhile *)node;
        MinicType condition = check_expression(ctx, while_stmt->cond, scope);

        mark_scope(ctx, node, scope);
        if (condition != MINIC_TYPE_INVALID && condition != MINIC_TYPE_BOOL) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, while_stmt->cond->span,
                        "while 条件表达式必须是 bool 类型");
        }
        check_statement(ctx, while_stmt->body, scope);
        break;
    }
    case AST_ASSIGN: {
        AstAssign *assign = (AstAssign *)node;
        SymbolId target = symbol_lookup(ctx->symbols, scope, assign->name);
        MinicType value_type;

        if (target == 0) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, assign->name_span,
                        "变量 %s 未声明", assign->name);
        }
        value_type = check_expression(ctx, assign->value, scope);
        annotate(ctx, node, MINIC_TYPE_INVALID, target, scope);
        if (target != 0 && value_type != MINIC_TYPE_INVALID &&
            value_type != symbol_get(ctx->symbols, target)->type) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, assign->value->span,
                        "赋值类型错误：期望 %s，得到 %s",
                        minic_type_name(symbol_get(ctx->symbols, target)->type),
                        minic_type_name(value_type));
        }
        break;
    }
    case AST_EMPTY:
        mark_scope(ctx, node, scope);
        break;
    case AST_WRITE_BYTE: {
        AstWriteByte *write_byte = (AstWriteByte *)node;
        MinicType value_type = check_expression(ctx, write_byte->value, scope);

        mark_scope(ctx, node, scope);
        if (value_type != MINIC_TYPE_INVALID && value_type != MINIC_TYPE_INT) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, write_byte->value->span,
                        "write_byte 的参数必须是 int 类型");
        }
        break;
    }
    case AST_STORE: {
        AstStore *store = (AstStore *)node;
        MinicType address_type = check_expression(ctx, store->address, scope);
        MinicType value_type = check_expression(ctx, store->value, scope);

        mark_scope(ctx, node, scope);
        if (address_type != MINIC_TYPE_INVALID &&
            address_type != MINIC_TYPE_INT) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, store->address->span,
                        "store 的地址必须是 int 类型");
        }
        if (value_type != MINIC_TYPE_INVALID && value_type != MINIC_TYPE_INT) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, store->value->span,
                        "store 的值必须是 int 类型");
        }
        break;
    }
    case AST_PRINT_INT: {
        AstPrintInt *print_int = (AstPrintInt *)node;
        MinicType value_type = check_expression(ctx, print_int->value, scope);

        mark_scope(ctx, node, scope);
        if (value_type != MINIC_TYPE_INVALID && value_type != MINIC_TYPE_INT) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, print_int->value->span,
                        "printi 的参数必须是 int 类型");
        }
        break;
    }
    case AST_PRINT_BOOL: {
        AstPrintBool *print_bool = (AstPrintBool *)node;
        MinicType value_type = check_expression(ctx, print_bool->value, scope);

        mark_scope(ctx, node, scope);
        if (value_type != MINIC_TYPE_INVALID && value_type != MINIC_TYPE_BOOL) {
            diag_report(ctx->diagnostics, DIAG_SEMANTIC, print_bool->value->span,
                        "printb 的参数必须是 bool 类型");
        }
        break;
    }
    default:
        diag_report(ctx->diagnostics, DIAG_INTERNAL, node->span,
                    "语句位置出现非法节点");
        break;
    }
}

bool semantic_analyze_with_symbols(AstProgram *program,
                                   SemanticInfo **out_semantic,
                                   SymbolTable **out_symbols,
                                   DiagnosticList *diagnostics)
{
    Compilation *compilation;
    SemanticInfo *info;
    SemContext ctx;
    uint64_t max_id;
    ScopeId root;

    if (out_symbols != NULL) {
        *out_symbols = NULL;
    }
    if (out_semantic == NULL || program == NULL || diagnostics == NULL) {
        return false;
    }
    *out_semantic = NULL;
    compilation = diagnostics->compilation;
    if (compilation == NULL) {
        return false;
    }

    info = (SemanticInfo *)compilation_alloc(compilation, sizeof(SemanticInfo));
    if (info == NULL) {
        return false;
    }
    memset(info, 0, sizeof(*info));
    info->compilation = compilation;

    info->symbols = symbol_table_create(compilation);
    if (info->symbols == NULL) {
        diag_report(diagnostics, DIAG_INTERNAL, program->base.span,
                    "内存分配失败");
        return false;
    }

    /* 按节点 id 分配标注数组（id 从 1 开始，0 号槽位不用） */
    max_id = max_node_id(&program->base);
    info->node_count = (size_t)max_id + 1;
    info->node_types =
        (MinicType *)compilation_alloc_array(compilation, info->node_count,
                                             sizeof(MinicType));
    info->node_symbols =
        (SymbolId *)compilation_alloc_array(compilation, info->node_count,
                                            sizeof(SymbolId));
    info->node_scopes =
        (ScopeId *)compilation_alloc_array(compilation, info->node_count,
                                           sizeof(ScopeId));
    if (info->node_types == NULL || info->node_symbols == NULL ||
        info->node_scopes == NULL) {
        diag_report(diagnostics, DIAG_INTERNAL, program->base.span,
                    "内存分配失败");
        return false;
    }

    ctx.compilation = compilation;
    ctx.symbols = info->symbols;
    ctx.diagnostics = diagnostics;
    ctx.info = info;
    ctx.oom = false;

    /* main 最外层语句块是根作用域，编号为 1 */
    root = symbol_add_scope(info->symbols, compilation, 0);
    if (root == 0) {
        diag_report(diagnostics, DIAG_INTERNAL, program->base.span,
                    "内存分配失败");
        return false;
    }
    info->root_scope = root;
    annotate(&ctx, &program->base, MINIC_TYPE_INVALID, 0, root);
    if (program->body != NULL) {
        annotate(&ctx, &program->body->base, MINIC_TYPE_INVALID, 0, root);
        check_block_items(&ctx, program->body, root, true);
    }

    if (!ctx.oom && out_symbols != NULL) {
        *out_symbols = info->symbols;
    }
    if (ctx.oom || diag_count(diagnostics) > 0) {
        return false;
    }
    *out_semantic = info;
    return true;
}

bool semantic_analyze(AstProgram *program,
                      SemanticInfo **out_semantic,
                      DiagnosticList *diagnostics)
{
    return semantic_analyze_with_symbols(program, out_semantic, NULL, diagnostics);
}

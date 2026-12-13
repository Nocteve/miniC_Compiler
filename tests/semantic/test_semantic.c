/*
 * 语义分析测试：按《MiniC 语言规格说明书》第 6 章手工构造 AST，验证
 * 类型规则、作用域、遮蔽、初始化可见性、错误位置与多错误收集。
 * AST 结构使用 compiler/include/minic/ast.h 的正式接口，
 * 节点由本测试通过编译内存区分配填充，不依赖其构造函数实现。
 */
#include "minic/semantic.h"
#include "test_framework.h"

/* 便捷访问 SemanticInfo 标注（按节点 id 索引） */
#define TYPE_OF(info, id) ((info)->node_types[(id)])
#define SYM_OF(info, id) ((info)->node_symbols[(id)])
#define SCOPE_OF(info, id) ((info)->node_scopes[(id)])

static SourceSpan spn(uint32_t line, uint32_t column)
{
    SourceSpan span = {"test.mc", line, column, line * 100 + column, 1};
    return span;
}

static AstNode *new_node(Compilation *c, size_t size, AstKind kind,
                         uint64_t id, uint32_t line, uint32_t column)
{
    AstNode *node = (AstNode *)compilation_alloc(c, size);
    node->kind = kind;
    node->id = id;
    node->span = spn(line, column);
    return node;
}

static AstProgram *make_program(Compilation *c, uint64_t id, AstBlock *body)
{
    AstProgram *program = (AstProgram *)new_node(c, sizeof(AstProgram),
                                                 AST_PROGRAM, id, 1, 1);
    program->body = body;
    program->context = NULL; /* 测试不调用 ast_free_program */
    return program;
}

static AstBlock *make_block(Compilation *c, uint64_t id, uint32_t line,
                            AstNode **items, size_t count)
{
    AstBlock *block = (AstBlock *)new_node(c, sizeof(AstBlock),
                                           AST_BLOCK, id, line, 5);
    block->items = items;
    block->count = count;
    return block;
}

static AstDeclaration *make_decl(Compilation *c, uint64_t id, uint32_t line,
                                 uint32_t name_column, AstType type,
                                 const char *name, AstNode *init)
{
    AstDeclaration *decl = (AstDeclaration *)new_node(c, sizeof(AstDeclaration),
                                                      AST_DECLARATION, id, line, 5);
    decl->type = type;
    decl->name = name;
    decl->name_span = spn(line, name_column);
    decl->init = init;
    return decl;
}

static AstAssign *make_assign(Compilation *c, uint64_t id, uint32_t line,
                              uint32_t name_column, const char *name, AstNode *value)
{
    AstAssign *assign = (AstAssign *)new_node(c, sizeof(AstAssign),
                                              AST_ASSIGN, id, line, 9);
    assign->name = name;
    assign->name_span = spn(line, name_column);
    assign->value = value;
    return assign;
}

static AstIdentifier *make_varref(Compilation *c, uint64_t id, uint32_t line,
                                  uint32_t column, const char *name)
{
    AstIdentifier *ref = (AstIdentifier *)new_node(c, sizeof(AstIdentifier),
                                                   AST_IDENTIFIER, id, line, column);
    ref->name = name;
    ref->name_span = spn(line, column);
    return ref;
}

static AstIntLiteral *make_int(Compilation *c, uint64_t id, uint32_t line,
                               uint32_t column, int32_t value)
{
    AstIntLiteral *literal = (AstIntLiteral *)new_node(c, sizeof(AstIntLiteral),
                                                       AST_INT_LITERAL, id, line, column);
    literal->value = value;
    return literal;
}

static AstBoolLiteral *make_bool_lit(Compilation *c, uint64_t id, uint32_t line,
                                     uint32_t column, bool value)
{
    AstBoolLiteral *literal = (AstBoolLiteral *)new_node(c, sizeof(AstBoolLiteral),
                                                         AST_BOOL_LITERAL, id, line, column);
    literal->value = value;
    return literal;
}

static AstBinary *make_binary(Compilation *c, uint64_t id, uint32_t line,
                              uint32_t column, AstBinaryOp op,
                              AstNode *lhs, AstNode *rhs)
{
    AstBinary *binary = (AstBinary *)new_node(c, sizeof(AstBinary),
                                              AST_BINARY, id, line, column);
    binary->op = op;
    binary->lhs = lhs;
    binary->rhs = rhs;
    return binary;
}

static AstUnary *make_unary(Compilation *c, uint64_t id, uint32_t line,
                            uint32_t column, AstUnaryOp op, AstNode *operand)
{
    AstUnary *unary = (AstUnary *)new_node(c, sizeof(AstUnary),
                                           AST_UNARY, id, line, column);
    unary->op = op;
    unary->operand = operand;
    return unary;
}

static AstIf *make_if(Compilation *c, uint64_t id, uint32_t line,
                      AstNode *cond, AstNode *then_branch, AstNode *else_branch)
{
    AstIf *if_stmt = (AstIf *)new_node(c, sizeof(AstIf), AST_IF, id, line, 5);
    if_stmt->cond = cond;
    if_stmt->then_branch = then_branch;
    if_stmt->else_branch = else_branch;
    return if_stmt;
}

static AstWhile *make_while(Compilation *c, uint64_t id, uint32_t line,
                            AstNode *cond, AstNode *body)
{
    AstWhile *while_stmt = (AstWhile *)new_node(c, sizeof(AstWhile),
                                                AST_WHILE, id, line, 5);
    while_stmt->cond = cond;
    while_stmt->body = body;
    return while_stmt;
}

static AstEmpty *make_empty(Compilation *c, uint64_t id, uint32_t line, uint32_t column)
{
    return (AstEmpty *)new_node(c, sizeof(AstEmpty), AST_EMPTY, id, line, column);
}

static AstReadByte *make_read_byte(Compilation *c, uint64_t id, uint32_t line,
                                   uint32_t column)
{
    return (AstReadByte *)new_node(c, sizeof(AstReadByte), AST_READ_BYTE,
                                   id, line, column);
}

static AstLoad *make_load(Compilation *c, uint64_t id, uint32_t line,
                          uint32_t column, AstNode *address)
{
    AstLoad *load = (AstLoad *)new_node(c, sizeof(AstLoad), AST_LOAD,
                                        id, line, column);
    load->address = address;
    return load;
}

static AstWriteByte *make_write_byte(Compilation *c, uint64_t id, uint32_t line,
                                     uint32_t column, AstNode *value)
{
    AstWriteByte *stmt = (AstWriteByte *)new_node(c, sizeof(AstWriteByte),
                                                  AST_WRITE_BYTE, id, line, column);
    stmt->value = value;
    return stmt;
}

static AstStore *make_store(Compilation *c, uint64_t id, uint32_t line,
                            uint32_t column, AstNode *address, AstNode *value)
{
    AstStore *stmt = (AstStore *)new_node(c, sizeof(AstStore), AST_STORE,
                                          id, line, column);
    stmt->address = address;
    stmt->value = value;
    return stmt;
}

static AstPrintInt *make_print_int(Compilation *c, uint64_t id, uint32_t line,
                                   uint32_t column, AstNode *value)
{
    AstPrintInt *stmt = (AstPrintInt *)new_node(c, sizeof(AstPrintInt),
                                                AST_PRINT_INT, id, line, column);
    stmt->value = value;
    return stmt;
}

static AstPrintBool *make_print_bool(Compilation *c, uint64_t id, uint32_t line,
                                     uint32_t column, AstNode *value)
{
    AstPrintBool *stmt = (AstPrintBool *)new_node(c, sizeof(AstPrintBool),
                                                  AST_PRINT_BOOL, id, line, column);
    stmt->value = value;
    return stmt;
}

/*
 * 规格 9.1 简化版程序：
 *   int main() {
 *       int a = 3;                 -- n3
 *       bool same;                 -- n5
 *       { int a = 1; a = a + 1; }  -- n6 块，n7 声明，n9 赋值
 *       if (same) { a = a + 10; }  -- n13，n15 块，n16 赋值
 *   }
 */
static AstProgram *build_shadow_program(Compilation *c, SemanticInfo **out_info,
                                        DiagnosticList *diags)
{
    AstNode *inner_items[2];
    AstNode *then_items[1];
    AstNode *root_items[4];
    AstProgram *program;

    inner_items[0] = (AstNode *)make_decl(c, 7, 6, 13, AST_TYPE_INT, "a",
                                          (AstNode *)make_int(c, 8, 6, 17, 1));
    inner_items[1] = (AstNode *)make_assign(
        c, 9, 7, 9, "a",
        (AstNode *)make_binary(c, 10, 7, 14, AST_BIN_ADD,
                               (AstNode *)make_varref(c, 11, 7, 9, "a"),
                               (AstNode *)make_int(c, 12, 7, 18, 1)));

    then_items[0] = (AstNode *)make_assign(
        c, 16, 10, 9, "a",
        (AstNode *)make_binary(c, 17, 10, 14, AST_BIN_ADD,
                               (AstNode *)make_varref(c, 18, 10, 13, "a"),
                               (AstNode *)make_int(c, 19, 10, 18, 10)));

    root_items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "a",
                                         (AstNode *)make_int(c, 4, 2, 13, 3));
    root_items[1] = (AstNode *)make_decl(c, 5, 3, 9, AST_TYPE_BOOL, "same", NULL);
    root_items[2] = (AstNode *)make_block(c, 6, 5, inner_items, 2);
    root_items[3] = (AstNode *)make_if(c, 13, 9,
                                       (AstNode *)make_varref(c, 14, 9, 9, "same"),
                                       (AstNode *)make_block(c, 15, 9, then_items, 1),
                                       NULL);
    program = make_program(c, 1, make_block(c, 2, 1, root_items, 4));
    CHECK(semantic_analyze(program, out_info, diags));
    return program;
}

static void test_valid_program_annotations(void)
{
    Compilation *c = compilation_create("valid.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstProgram *program;

    diag_list_init(&diags, c);
    program = build_shadow_program(c, &info, &diags);
    (void)program; /* 标注通过 SemanticInfo 断言，程序根节点此处无需再访问 */

    CHECK(diag_count(&diags) == 0);
    CHECK(info != NULL);
    CHECK(info->root_scope == 1);
    CHECK(symbol_count(info->symbols) == 3);
    /* 作用域：main 最外层块 1、内层块 2、if 分支块 3 */
    CHECK(scope_count(info->symbols) == 3);

    /* 符号按声明顺序编号，ir_name 唯一 */
    const Symbol *s1 = symbol_get(info->symbols, 1);
    const Symbol *s2 = symbol_get(info->symbols, 2);
    const Symbol *s3 = symbol_get(info->symbols, 3);
    CHECK(s1 != NULL && s2 != NULL && s3 != NULL);
    CHECK_STREQ("v1", s1->ir_name);
    CHECK_STREQ("v2", s2->ir_name);
    CHECK_STREQ("v3", s3->ir_name);
    CHECK_STREQ("a", s1->name);
    CHECK(s1->type == MINIC_TYPE_INT && s1->scope_id == 1 && s1->main_outer);
    CHECK(s2->type == MINIC_TYPE_BOOL && s2->scope_id == 1 && s2->main_outer);
    CHECK(s3->type == MINIC_TYPE_INT && s3->scope_id == 2 && !s3->main_outer);

    /* 作用域树：根块 2 号节点标注为 1 号作用域，2/3 号作用域父节点为 1 号 */
    CHECK(SCOPE_OF(info, 2) == 1);
    CHECK(scope_get(info->symbols, 2)->parent == 1);
    CHECK(scope_get(info->symbols, 3)->parent == 1);
    CHECK(SCOPE_OF(info, 15) == 3); /* if 的 then 分支块引入 3 号作用域 */

    /* 声明节点标注自身符号 */
    CHECK(SYM_OF(info, 3) == 1);  /* 外层 int a */
    CHECK(SCOPE_OF(info, 6) == 2); /* 内层块引入 2 号作用域 */
    CHECK(SYM_OF(info, 7) == 3);  /* 内层 int a 是符号 3 */

    /* 内层赋值及其变量引用绑定内层符号 3 */
    CHECK(SYM_OF(info, 9) == 3);
    CHECK(TYPE_OF(info, 10) == MINIC_TYPE_INT);
    CHECK(SYM_OF(info, 11) == 3);
    CHECK(TYPE_OF(info, 11) == MINIC_TYPE_INT);

    /* if 分支内的赋值绑定外层符号 1（离开内层块后遮蔽结束） */
    CHECK(TYPE_OF(info, 14) == MINIC_TYPE_BOOL);
    CHECK(SYM_OF(info, 14) == 2);
    CHECK(SYM_OF(info, 16) == 1);
    CHECK(SYM_OF(info, 18) == 1);
    compilation_destroy(c);
}

static void test_undeclared_variable(void)
{
    Compilation *c = compilation_create("undecl.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[1];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_assign(c, 3, 2, 5, "x",
                                      (AstNode *)make_int(c, 4, 2, 9, 1));
    program = make_program(c, 1, make_block(c, 2, 1, items, 1));

    CHECK(!semantic_analyze(program, &info, &diags));
    CHECK(info == NULL);
    CHECK(diag_count(&diags) == 1);
    CHECK(diags.data[0].stage == DIAG_SEMANTIC);
    CHECK_STREQ("变量 x 未声明", diags.data[0].message);
    CHECK(diags.data[0].span.line == 2);
    CHECK(diags.data[0].span.column == 5);
    compilation_destroy(c);
}

static void test_duplicate_declaration(void)
{
    Compilation *c = compilation_create("dup.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[2];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "a", NULL);
    items[1] = (AstNode *)make_decl(c, 4, 3, 9, AST_TYPE_INT, "a", NULL);
    program = make_program(c, 1, make_block(c, 2, 1, items, 2));

    CHECK(!semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 1);
    CHECK_STREQ("变量 a 重复声明", diags.data[0].message);
    CHECK(diags.data[0].span.line == 3);
    CHECK(diags.data[0].span.column == 9);
    compilation_destroy(c);
}

static void test_multiple_type_errors_collected(void)
{
    /* 三个相互独立的初始化类型错误必须全部被收集 */
    Compilation *c = compilation_create("multi.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[3];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_BOOL, "b",
                                    (AstNode *)make_int(c, 4, 2, 17, 1));
    items[1] = (AstNode *)make_decl(c, 5, 3, 9, AST_TYPE_INT, "a",
                                    (AstNode *)make_bool_lit(c, 6, 3, 17, true));
    items[2] = (AstNode *)make_decl(c, 7, 4, 9, AST_TYPE_BOOL, "cc",
                                    (AstNode *)make_varref(c, 8, 4, 17, "a"));
    program = make_program(c, 1, make_block(c, 2, 1, items, 3));

    CHECK(!semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 3);
    CHECK(diags.data[0].span.line == 2);
    CHECK_CONTAINS(diags.data[0].message, "期望 bool");
    CHECK_CONTAINS(diags.data[0].message, "得到 int");
    CHECK(diags.data[1].span.line == 3);
    CHECK_CONTAINS(diags.data[1].message, "期望 int");
    CHECK_CONTAINS(diags.data[1].message, "得到 bool");
    CHECK(diags.data[2].span.line == 4);
    CHECK_CONTAINS(diags.data[2].message, "期望 bool");
    compilation_destroy(c);
}

static void test_assignment_type_mismatch(void)
{
    Compilation *c = compilation_create("assign.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[3];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "a", NULL);
    items[1] = (AstNode *)make_decl(c, 4, 3, 9, AST_TYPE_BOOL, "b",
                                    (AstNode *)make_bool_lit(c, 5, 3, 17, true));
    items[2] = (AstNode *)make_assign(c, 6, 4, 5, "a",
                                      (AstNode *)make_varref(c, 7, 4, 9, "b"));
    program = make_program(c, 1, make_block(c, 2, 1, items, 3));

    CHECK(!semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 1);
    CHECK_CONTAINS(diags.data[0].message, "赋值类型错误");
    CHECK_CONTAINS(diags.data[0].message, "期望 int");
    CHECK_CONTAINS(diags.data[0].message, "得到 bool");
    /* 错误位置指向右侧表达式 */
    CHECK(diags.data[0].span.line == 4);
    CHECK(diags.data[0].span.column == 9);
    compilation_destroy(c);
}

static void test_expression_operand_rules(void)
{
    /* 规格 6.2：五类非法表达式各产生一条错误 */
    Compilation *c = compilation_create("expr.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[5];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "x1",
        (AstNode *)make_binary(c, 4, 2, 17, AST_BIN_ADD,
                               (AstNode *)make_int(c, 5, 2, 13, 1),
                               (AstNode *)make_bool_lit(c, 6, 2, 21, true)));
    items[1] = (AstNode *)make_decl(c, 7, 3, 9, AST_TYPE_BOOL, "y1",
        (AstNode *)make_unary(c, 8, 3, 13, AST_UNARY_NOT,
                              (AstNode *)make_int(c, 9, 3, 14, 1)));
    items[2] = (AstNode *)make_decl(c, 10, 4, 9, AST_TYPE_BOOL, "y2",
        (AstNode *)make_binary(c, 11, 4, 17, AST_BIN_AND,
                               (AstNode *)make_int(c, 12, 4, 13, 1),
                               (AstNode *)make_bool_lit(c, 13, 4, 21, false)));
    items[3] = (AstNode *)make_decl(c, 14, 5, 9, AST_TYPE_BOOL, "y3",
        (AstNode *)make_binary(c, 15, 5, 17, AST_BIN_LT,
                               (AstNode *)make_int(c, 16, 5, 13, 1),
                               (AstNode *)make_bool_lit(c, 17, 5, 21, false)));
    items[4] = (AstNode *)make_decl(c, 18, 6, 9, AST_TYPE_BOOL, "y4",
        (AstNode *)make_binary(c, 19, 6, 17, AST_BIN_EQ,
                               (AstNode *)make_int(c, 20, 6, 13, 1),
                               (AstNode *)make_bool_lit(c, 21, 6, 21, true)));
    program = make_program(c, 1, make_block(c, 2, 1, items, 5));

    CHECK(!semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 5);
    CHECK_CONTAINS(diags.data[0].message, "算术运算");
    CHECK_CONTAINS(diags.data[1].message, "bool 类型");
    CHECK_CONTAINS(diags.data[2].message, "逻辑运算");
    CHECK_CONTAINS(diags.data[3].message, "关系运算");
    CHECK_CONTAINS(diags.data[4].message, "相等运算");
    compilation_destroy(c);
}

static void test_equality_allows_matching_types(void)
{
    /* bool == bool 允许；int + int 允许 */
    Compilation *c = compilation_create("eq.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[2];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_BOOL, "p",
        (AstNode *)make_binary(c, 4, 2, 17, AST_BIN_EQ,
                               (AstNode *)make_bool_lit(c, 5, 2, 13, true),
                               (AstNode *)make_bool_lit(c, 6, 2, 21, false)));
    items[1] = (AstNode *)make_decl(c, 7, 3, 9, AST_TYPE_INT, "q",
        (AstNode *)make_binary(c, 8, 3, 17, AST_BIN_ADD,
                               (AstNode *)make_int(c, 9, 3, 13, 1),
                               (AstNode *)make_int(c, 10, 3, 18, 2)));
    program = make_program(c, 1, make_block(c, 2, 1, items, 2));

    CHECK(semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 0);
    CHECK(TYPE_OF(info, 4) == MINIC_TYPE_BOOL);
    CHECK(TYPE_OF(info, 8) == MINIC_TYPE_INT);
    compilation_destroy(c);
}

static void test_condition_must_be_bool(void)
{
    Compilation *c = compilation_create("cond.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[3];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "a",
                                    (AstNode *)make_int(c, 4, 2, 13, 1));
    items[1] = (AstNode *)make_if(c, 5, 3,
                                  (AstNode *)make_varref(c, 6, 3, 9, "a"),
                                  (AstNode *)make_empty(c, 7, 3, 12), NULL);
    items[2] = (AstNode *)make_while(c, 8, 4,
                                     (AstNode *)make_varref(c, 9, 4, 12, "a"),
                                     (AstNode *)make_empty(c, 10, 4, 15));
    program = make_program(c, 1, make_block(c, 2, 1, items, 3));

    CHECK(!semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 2);
    CHECK_STREQ("if 条件表达式必须是 bool 类型", diags.data[0].message);
    CHECK(diags.data[0].span.line == 3);
    CHECK(diags.data[0].span.column == 9);
    CHECK_STREQ("while 条件表达式必须是 bool 类型", diags.data[1].message);
    CHECK(diags.data[1].span.line == 4);
    CHECK(diags.data[1].span.column == 12);
    compilation_destroy(c);
}

static void test_init_binds_outer_scope(void)
{
    /* 规格 6.6：内层初始化表达式中的 a 指向外层变量 */
    Compilation *c = compilation_create("bind.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *inner_items[1];
    AstNode *root_items[3];
    AstProgram *program;

    diag_list_init(&diags, c);
    inner_items[0] = (AstNode *)make_decl(c, 7, 4, 9, AST_TYPE_INT, "a",
        (AstNode *)make_binary(c, 8, 4, 17, AST_BIN_ADD,
                               (AstNode *)make_varref(c, 9, 4, 13, "a"),
                               (AstNode *)make_int(c, 10, 4, 21, 1)));
    root_items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "a",
                                         (AstNode *)make_int(c, 4, 2, 13, 1));
    root_items[1] = (AstNode *)make_block(c, 6, 3, inner_items, 1);
    root_items[2] = (AstNode *)make_assign(
        c, 11, 5, 5, "a",
        (AstNode *)make_binary(c, 12, 5, 14, AST_BIN_ADD,
                               (AstNode *)make_varref(c, 13, 5, 9, "a"),
                               (AstNode *)make_int(c, 14, 5, 18, 10)));
    program = make_program(c, 1, make_block(c, 2, 1, root_items, 3));

    CHECK(semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 0);
    /* 初始化表达式中的 a 绑定外层符号 1，而非正在声明的内层符号 2 */
    CHECK(SYM_OF(info, 9) == 1);
    CHECK(SYM_OF(info, 7) == 2);
    /* 块结束后外层 a 重新可见 */
    CHECK(SYM_OF(info, 11) == 1);
    CHECK(SYM_OF(info, 13) == 1);
    compilation_destroy(c);
}

static void test_init_self_reference_without_outer(void)
{
    /* 规格 6.6：外层无同名声明时初始化引用自身报告未声明 */
    Compilation *c = compilation_create("self.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *inner_items[1];
    AstNode *root_items[1];
    AstProgram *program;

    diag_list_init(&diags, c);
    inner_items[0] = (AstNode *)make_decl(c, 6, 3, 9, AST_TYPE_INT, "a",
        (AstNode *)make_binary(c, 7, 3, 17, AST_BIN_ADD,
                               (AstNode *)make_varref(c, 8, 3, 13, "a"),
                               (AstNode *)make_int(c, 9, 3, 21, 1)));
    root_items[0] = (AstNode *)make_block(c, 5, 2, inner_items, 1);
    program = make_program(c, 1, make_block(c, 4, 1, root_items, 1));

    CHECK(!semantic_analyze(program, &info, &diags));
    /* 只有“未声明”一条错误：初始化表达式 INVALID 抑制级联的类型不匹配 */
    CHECK(diag_count(&diags) == 1);
    CHECK_STREQ("变量 a 未声明", diags.data[0].message);
    CHECK(diags.data[0].span.line == 3);
    CHECK(diags.data[0].span.column == 13);
    compilation_destroy(c);
}

static void test_builtin_io_type_rules(void)
{
    /* 内建表达式与语句的类型标注和检查 */
    Compilation *c = compilation_create("io.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[7];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "a",
        (AstNode *)make_read_byte(c, 4, 2, 13));
    items[1] = (AstNode *)make_decl(c, 5, 3, 9, AST_TYPE_INT, "addr",
        (AstNode *)make_int(c, 6, 3, 15, 1));
    items[2] = (AstNode *)make_write_byte(c, 7, 4, 5,
        (AstNode *)make_varref(c, 8, 4, 16, "a"));
    items[3] = (AstNode *)make_store(c, 9, 5, 5,
        (AstNode *)make_varref(c, 10, 5, 12, "addr"),
        (AstNode *)make_varref(c, 11, 5, 18, "a"));
    items[4] = (AstNode *)make_assign(c, 12, 6, 5, "a",
        (AstNode *)make_load(c, 13, 6, 9,
                             (AstNode *)make_varref(c, 14, 6, 14, "addr")));
    items[5] = (AstNode *)make_print_int(c, 15, 7, 5,
        (AstNode *)make_varref(c, 16, 7, 12, "a"));
    items[6] = (AstNode *)make_print_bool(c, 17, 8, 5,
        (AstNode *)make_binary(c, 18, 8, 12, AST_BIN_GT,
                               (AstNode *)make_varref(c, 19, 8, 12, "a"),
                               (AstNode *)make_int(c, 20, 8, 16, 0)));
    program = make_program(c, 1, make_block(c, 2, 1, items, 7));

    CHECK(semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 0);
    CHECK(TYPE_OF(info, 4) == MINIC_TYPE_INT);   /* read_byte() */
    CHECK(TYPE_OF(info, 13) == MINIC_TYPE_INT);  /* load(...) */
    CHECK(SCOPE_OF(info, 7) == 1);               /* 语句标注作用域 */
    compilation_destroy(c);
}

static void test_builtin_io_type_errors(void)
{
    /* 内建的参数类型错误各产生一条诊断 */
    Compilation *c = compilation_create("ioerr.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *items[8];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "a",
        (AstNode *)make_int(c, 4, 2, 13, 1));
    items[1] = (AstNode *)make_decl(c, 5, 3, 9, AST_TYPE_BOOL, "b",
        (AstNode *)make_bool_lit(c, 6, 3, 15, true));
    items[2] = (AstNode *)make_write_byte(c, 7, 4, 5,
        (AstNode *)make_varref(c, 8, 4, 16, "b"));
    items[3] = (AstNode *)make_store(c, 9, 5, 5,
        (AstNode *)make_varref(c, 10, 5, 12, "b"),
        (AstNode *)make_int(c, 11, 5, 15, 1));
    items[4] = (AstNode *)make_store(c, 12, 6, 5,
        (AstNode *)make_int(c, 13, 6, 12, 0),
        (AstNode *)make_varref(c, 14, 6, 15, "b"));
    items[5] = (AstNode *)make_print_int(c, 15, 7, 5,
        (AstNode *)make_varref(c, 16, 7, 12, "b"));
    items[6] = (AstNode *)make_print_bool(c, 17, 8, 5,
        (AstNode *)make_varref(c, 18, 8, 12, "a"));
    items[7] = (AstNode *)make_decl(c, 19, 9, 9, AST_TYPE_INT, "d",
        (AstNode *)make_load(c, 20, 9, 13,
                             (AstNode *)make_varref(c, 21, 9, 18, "b")));
    program = make_program(c, 1, make_block(c, 2, 1, items, 8));

    CHECK(!semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 6);
    CHECK_CONTAINS(diags.data[0].message, "write_byte 的参数必须是 int 类型");
    CHECK_CONTAINS(diags.data[1].message, "store 的地址必须是 int 类型");
    CHECK_CONTAINS(diags.data[2].message, "store 的值必须是 int 类型");
    CHECK_CONTAINS(diags.data[3].message, "printi 的参数必须是 int 类型");
    CHECK_CONTAINS(diags.data[4].message, "printb 的参数必须是 bool 类型");
    CHECK_CONTAINS(diags.data[5].message, "load 的地址必须是 int 类型");
    CHECK(diags.data[5].span.line == 9);
    compilation_destroy(c);
}

static void test_nested_scope_chain_lookup(void)
{
    /* 三层作用域：从内向外穿透两层查找 */
    Compilation *c = compilation_create("chain.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    AstNode *deep_items[1];
    AstNode *mid_items[1];
    AstNode *root_items[2];
    AstProgram *program;

    diag_list_init(&diags, c);
    deep_items[0] = (AstNode *)make_assign(c, 8, 4, 13, "x",
                                           (AstNode *)make_int(c, 9, 4, 17, 1));
    mid_items[0] = (AstNode *)make_block(c, 7, 3, deep_items, 1);
    root_items[0] = (AstNode *)make_decl(c, 2, 1, 9, AST_TYPE_INT, "x", NULL);
    root_items[1] = (AstNode *)make_block(c, 6, 2, mid_items, 1);
    program = make_program(c, 1, make_block(c, 5, 1, root_items, 2));

    CHECK(semantic_analyze(program, &info, &diags));
    CHECK(diag_count(&diags) == 0);
    CHECK(scope_count(info->symbols) == 3);
    CHECK(scope_get(info->symbols, 2)->parent == 1);
    CHECK(scope_get(info->symbols, 3)->parent == 2);
    CHECK(SYM_OF(info, 8) == 1);
    CHECK(SCOPE_OF(info, 8) == 3);
    compilation_destroy(c);
}

static void test_semantic_error_exports_partial_symbols(void)
{
    Compilation *c = compilation_create("partial.mc", "x");
    DiagnosticList diags;
    SemanticInfo *info = NULL;
    SymbolTable *symbols = NULL;
    AstNode *items[2];
    AstProgram *program;

    diag_list_init(&diags, c);
    items[0] = (AstNode *)make_decl(c, 3, 2, 9, AST_TYPE_INT, "a",
                                    (AstNode *)make_int(c, 4, 2, 13, 1));
    items[1] = (AstNode *)make_decl(c, 5, 3, 9, AST_TYPE_BOOL, "flag",
                                    (AstNode *)make_int(c, 6, 3, 17, 2));
    program = make_program(c, 1, make_block(c, 2, 1, items, 2));

    CHECK(!semantic_analyze_with_symbols(program, &info, &symbols, &diags));
    CHECK(info == NULL);
    CHECK(symbols != NULL);
    CHECK(symbol_count(symbols) == 2);
    CHECK(diag_count(&diags) == 1);
    compilation_destroy(c);
}

void suite_semantic(void)
{
    test_valid_program_annotations();
    test_undeclared_variable();
    test_duplicate_declaration();
    test_multiple_type_errors_collected();
    test_assignment_type_mismatch();
    test_expression_operand_rules();
    test_equality_allows_matching_types();
    test_condition_must_be_bool();
    test_init_binds_outer_scope();
    test_init_self_reference_without_outer();
    test_nested_scope_chain_lookup();
    test_semantic_error_exports_partial_symbols();
    test_builtin_io_type_rules();
    test_builtin_io_type_errors();
}

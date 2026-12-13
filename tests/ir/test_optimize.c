/* 优化器单元测试：常量折叠、跨基本块常量传播、分支化简、不可达代码消除、
 * 活跃变量与死亡临时变量消除、不动点、运行时语义保持。
 * 对应 docs/测试与验收方案.md 第 5 章优化专项测试 1~14。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ir_support.h"

#define MAX_STEPS 1000000

static void check_equivalence(const TacProgram *original,
                              const TacProgram *optimized) {
    IrExecResult a = ir_execute(original, MAX_STEPS);
    IrExecResult b = ir_execute(optimized, MAX_STEPS);
    if (!ir_exec_equal(&a, &b, original)) {
        char *before = ir_tac_text(original);
        char *after = ir_tac_text(optimized);
        printf("--- 原始 ---\n%s--- 优化后 ---\n%s", before, after);
        free(before);
        free(after);
    }
    CHECK(ir_exec_equal(&a, &b, original));
    ir_exec_result_free(&a);
    ir_exec_result_free(&b);
}

static TacProgram *generate_tac(AstProgram *program) {
    SemanticInfo *semantic = ir_semantic(program);
    if (!semantic)
        return NULL;
    DiagnosticList diagnostics;
    ir_diag_init(&diagnostics);
    TacProgram *tac = NULL;
    CHECK(tac_generate(program, semantic, &tac, &diagnostics));
    return tac;
}

static TacProgram *gen_block(AstNode **items, size_t count) {
    return generate_tac(ir_program(ir_block(items, count)));
}

/* 专项 1/2：常量算术、关系与布尔表达式折叠 */
static void test_constant_folding(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    TacOperand t2 = ir_tac_temp(&builder, MINIC_TYPE_BOOL);
    TacOperand t3 = ir_tac_temp(&builder, MINIC_TYPE_BOOL);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_BOOL);
    ir_emit_bin(&builder, t1, TAC_OP_ADD, tac_const_int(2), tac_const_int(3));
    ir_emit_bin(&builder, t2, TAC_OP_LT, tac_const_int(4), tac_const_int(5));
    ir_emit_unary(&builder, t3, TAC_UNOP_NOT, tac_const_bool(true));
    ir_emit_copy(&builder, v1, t1);
    ir_emit_copy(&builder, v2, t2);

    char *before = ir_tac_text(&builder.prog);
    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(report->constant_folds == 3); /* 2+3、4<5、!true 均折叠为常量 */
    CHECK(report->instructions_before == 5);
    CHECK(report->instructions_after == 2);
    CHECK(report->rounds >= 1);
    char *text = ir_tac_text(optimized);
    CHECK_STR_EQ("v1 = 5\nv2 = true\n", text);
    free(text);
    check_equivalence(&builder.prog, optimized);
    /* 专项要求：输入保持不变 */
    char *unchanged = ir_tac_text(&builder.prog);
    CHECK_STR_EQ(before, unchanged);
    free(before);
    free(unchanged);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 3：常量跨基本块（跨无条件跳转）传播 */
static void test_cross_block_propagation(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    TacOperand l1 = ir_tac_label(&builder);
    TacOperand l2 = ir_tac_label(&builder);
    ir_emit_const(&builder, v1, tac_const_int(7));
    ir_emit_jmp(&builder, l2);
    ir_emit_const(&builder, v1, tac_const_int(100)); /* 不可达块 */
    ir_emit_label(&builder, l1);                     /* 未被引用的标号 */
    ir_emit_label(&builder, l2);
    ir_emit_bin(&builder, t1, TAC_OP_MUL, v1, tac_const_int(2));
    ir_emit_copy(&builder, v2, t1);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(report->constant_propagations >= 2); /* v1 的使用与 t1 的使用 */
    CHECK(report->constant_folds >= 1);        /* t1 = 7 * 2 -> 14 */
    CHECK(report->unreachable_blocks_removed == 1);
    CHECK(!ir_tac_contains(optimized, "100"));
    CHECK(ir_tac_contains(optimized, "v2 = 14"));
    check_equivalence(&builder.prog, optimized);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 4：分支汇合处相同常量继续传播 */
static void test_join_same_constant(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_BOOL);
    TacOperand t2 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    TacOperand l1 = ir_tac_label(&builder);
    TacOperand l2 = ir_tac_label(&builder);
    TacOperand l3 = ir_tac_label(&builder);
    /* t1 依赖未赋值变量，条件非常量，两个分支都可达 */
    ir_emit_bin(&builder, t1, TAC_OP_LT, v1, tac_const_int(1));
    ir_emit_cjmp(&builder, t1, l1, l2);
    ir_emit_label(&builder, l1);
    ir_emit_const(&builder, v1, tac_const_int(5));
    ir_emit_jmp(&builder, l3);
    ir_emit_label(&builder, l2);
    ir_emit_const(&builder, v1, tac_const_int(5));
    ir_emit_label(&builder, l3);
    ir_emit_bin(&builder, t2, TAC_OP_ADD, v1, tac_const_int(1));
    ir_emit_copy(&builder, v2, t2);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(ir_tac_contains(optimized, "v2 = 6"));
    CHECK(!ir_tac_contains(optimized, "v1 + 1")); /* 汇合 CONST(5) 已传播 */
    CHECK(report->branches_simplified == 0);      /* 条件非常量，不得化简 */
    check_equivalence(&builder.prog, optimized);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 5：分支汇合处不同常量不得错误传播 */
static void test_join_different_constants(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_BOOL);
    TacOperand t2 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    TacOperand l1 = ir_tac_label(&builder);
    TacOperand l2 = ir_tac_label(&builder);
    TacOperand l3 = ir_tac_label(&builder);
    ir_emit_bin(&builder, t1, TAC_OP_LT, v1, tac_const_int(1));
    ir_emit_cjmp(&builder, t1, l1, l2);
    ir_emit_label(&builder, l1);
    ir_emit_const(&builder, v1, tac_const_int(5));
    ir_emit_jmp(&builder, l3);
    ir_emit_label(&builder, l2);
    ir_emit_const(&builder, v1, tac_const_int(9));
    ir_emit_label(&builder, l3);
    ir_emit_bin(&builder, t2, TAC_OP_ADD, v1, tac_const_int(1));
    ir_emit_copy(&builder, v2, t2);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(ir_tac_contains(optimized, "v1 + 1")); /* NAC，禁止折叠 */
    CHECK(report->constant_folds == 0);
    check_equivalence(&builder.prog, optimized);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 6：循环变量不得被当作循环不变常量传播 */
static void test_loop_variable_not_constant(void) {
    AstNode *cond = ir_binary(AST_BIN_LT,
                              ir_var("i", MINIC_TYPE_INT),
                              ir_int(3));
    AstNode *body = ir_block2(
        ir_assign("i", ir_binary(AST_BIN_ADD,
                                 ir_var("i", MINIC_TYPE_INT), ir_int(1))),
        NULL);
    AstNode *items[] = {
        ir_decl("i", MINIC_TYPE_INT, ir_int(0)),
        ir_while(cond, body),
        ir_decl("x", MINIC_TYPE_INT, ir_var("i", MINIC_TYPE_INT)),
    };
    TacProgram *tac = generate_tac(ir_program(ir_block(items, 3)));
    if (!tac)
        return;

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(tac, &optimized, &report));
    CHECK(ir_tac_contains(optimized, "v1 < 3")); /* 汇合后 v1 为 NAC，不得替换 */
    check_equivalence(tac, optimized);
    bool found = false;
    IrExecResult exec = ir_execute(optimized, MAX_STEPS);
    CHECK(ir_exec_var(&exec, optimized, 2, &found) == 3 && found);
    ir_exec_result_free(&exec);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    tac_program_destroy(tac);
    free(tac);
}

/* 专项 7：常量条件化简及不可达分支删除 */
static void test_branch_simplification_and_unreachable(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_BOOL);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand l1 = ir_tac_label(&builder);
    TacOperand l2 = ir_tac_label(&builder);
    TacOperand l3 = ir_tac_label(&builder);
    ir_emit_const(&builder, v1, tac_const_bool(true));
    ir_emit_cjmp(&builder, v1, l1, l2);
    ir_emit_label(&builder, l1);
    ir_emit_const(&builder, v2, tac_const_int(1));
    ir_emit_jmp(&builder, l3);
    ir_emit_label(&builder, l2);
    ir_emit_const(&builder, v2, tac_const_int(2));
    ir_emit_label(&builder, l3);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(report->branches_simplified == 1);
    CHECK(report->unreachable_blocks_removed >= 1);
    CHECK(!ir_tac_contains(optimized, "Cjmp"));
    CHECK(!ir_tac_contains(optimized, "v2 = 2"));
    check_equivalence(&builder.prog, optimized);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 8：不可达分支中的除零不得导致运行时错误 */
static void test_div_zero_in_unreachable_branch(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_BOOL);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    TacOperand l1 = ir_tac_label(&builder);
    TacOperand l2 = ir_tac_label(&builder);
    TacOperand l3 = ir_tac_label(&builder);
    ir_emit_const(&builder, v1, tac_const_bool(true));
    ir_emit_cjmp(&builder, v1, l1, l2);
    ir_emit_label(&builder, l1);
    ir_emit_const(&builder, v2, tac_const_int(1));
    ir_emit_jmp(&builder, l3);
    ir_emit_label(&builder, l2);
    ir_emit_bin(&builder, t1, TAC_OP_DIV, tac_const_int(1), tac_const_int(0));
    ir_emit_copy(&builder, v2, t1);
    ir_emit_label(&builder, l3);

    CHECK(ir_tac_contains(&builder.prog, "1 / 0"));
    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(report->constant_folds == 0); /* 除零不得折叠 */
    CHECK(!ir_tac_contains(optimized, "1 / 0"));
    IrExecResult exec = ir_execute(optimized, MAX_STEPS);
    CHECK(exec.ok); /* 优化后执行不得除零 */
    ir_exec_result_free(&exec);
    check_equivalence(&builder.prog, optimized);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 9：可达的除零必须保留，错误类别与位置保持一致 */
static void test_div_zero_kept_with_position(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    ir_emit_const(&builder, v1, tac_const_int(0));
    ir_tac_emit(&builder, TAC_INSN_BINARY, TAC_OP_DIV,
                tac_const_int(10), v1, TAC_NO_OPERAND, t1,
                ir_span_at(7, 5, 6));
    ir_emit_copy(&builder, v2, t1);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(ir_tac_contains(optimized, "10 / 0")); /* 不折叠、不删除 */
    IrExecResult before = ir_execute(&builder.prog, MAX_STEPS);
    IrExecResult after = ir_execute(optimized, MAX_STEPS);
    CHECK(!before.ok && strcmp(before.error_kind, "division-by-zero") == 0);
    CHECK(before.error_line == 7 && before.error_column == 5);
    CHECK(ir_exec_equal(&before, &after, &builder.prog));
    ir_exec_result_free(&before);
    ir_exec_result_free(&after);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 10：可能溢出的死亡算术结果不得被直接删除 */
static void test_dead_overflowing_arithmetic_kept(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    ir_emit_bin(&builder, t1, TAC_OP_ADD,
                tac_const_int(2147483647), tac_const_int(1));

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(optimized->instruction_count == 1);
    CHECK(ir_tac_contains(optimized, "2147483647 + 1"));
    CHECK(report->constant_folds == 0);
    CHECK(report->dead_temporary_instructions_removed == 0);
    IrExecResult exec = ir_execute(optimized, MAX_STEPS);
    CHECK(!exec.ok && strcmp(exec.error_kind, "integer-overflow") == 0);
    ir_exec_result_free(&exec);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 11a：无运行时错误的死亡临时变量可以删除 */
static void test_dead_temporary_removed(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    ir_emit_bin(&builder, t1, TAC_OP_ADD, tac_const_int(2), tac_const_int(3));

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(optimized->instruction_count == 0);
    CHECK(report->dead_temporary_instructions_removed == 1);
    IrExecResult before = ir_execute(&builder.prog, MAX_STEPS);
    IrExecResult after = ir_execute(optimized, MAX_STEPS);
    CHECK(ir_exec_equal(&before, &after, &builder.prog));
    ir_exec_result_free(&before);
    ir_exec_result_free(&after);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 11b：源变量最终值相关写入必须保留 */
static void test_source_variable_writes_kept(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand t1 = ir_tac_temp(&builder, MINIC_TYPE_INT);
    ir_emit_const(&builder, t1, tac_const_int(5));
    ir_emit_copy(&builder, v1, t1);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    char *text = ir_tac_text(optimized);
    CHECK_STR_EQ("v1 = 5\n", text);
    free(text);
    check_equivalence(&builder.prog, optimized);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

/* 专项 12：短路表达式优化前后结果一致（规格 9.2 示例程序） */
static void test_short_circuit_equivalence(void) {
    AstNode *div_expr = ir_binary(AST_BIN_DIV,
                                  ir_var("b", MINIC_TYPE_INT),
                                  ir_var("a", MINIC_TYPE_INT));
    ir_set_span(div_expr, 6, 24, 5);
    AstNode *cond = ir_binary(
        AST_BIN_AND,
        ir_binary(AST_BIN_NE, ir_var("a", MINIC_TYPE_INT), ir_int(0)),
        ir_binary(AST_BIN_GT, div_expr, ir_int(1)));
    AstNode *or_expr = ir_binary(
        AST_BIN_OR,
        ir_binary(AST_BIN_EQ, ir_var("a", MINIC_TYPE_INT), ir_int(0)),
        ir_binary(AST_BIN_GT,
                  ir_binary(AST_BIN_DIV,
                            ir_var("b", MINIC_TYPE_INT),
                            ir_var("a", MINIC_TYPE_INT)),
                  ir_int(1)));
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(0)),
        ir_decl("b", MINIC_TYPE_INT, ir_int(10)),
        ir_decl("flag", MINIC_TYPE_BOOL, ir_bool(false)),
        ir_if(cond,
              ir_block2(ir_assign("b", ir_int(0)), NULL),
              ir_block2(ir_assign("b", ir_binary(AST_BIN_ADD,
                                                 ir_var("b", MINIC_TYPE_INT),
                                                 ir_int(1))), NULL)),
        ir_assign("flag", or_expr),
    };
    TacProgram *tac = generate_tac(ir_program(ir_block(items, 5)));
    if (!tac)
        return;

    /* 短路求值使两处 b / a 都不会实际执行 */
    IrExecResult raw = ir_execute(tac, MAX_STEPS);
    CHECK(raw.ok);
    bool found = false;
    CHECK(ir_exec_var(&raw, tac, 1, &found) == 0 && found);   /* a = 0 */
    CHECK(ir_exec_var(&raw, tac, 2, &found) == 11 && found);  /* b = 11 */
    CHECK(ir_exec_var(&raw, tac, 3, &found) == 1 && found);   /* flag = true */
    ir_exec_result_free(&raw);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(tac, &optimized, &report));
    check_equivalence(tac, optimized);
    IrExecResult opt = ir_execute(optimized, MAX_STEPS);
    CHECK(opt.ok); /* 优化后同样不得除零 */
    ir_exec_result_free(&opt);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    tac_program_destroy(tac);
    free(tac);
}

/* 专项 13：多轮优化最终达到不动点 */
static void test_fixpoint(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_BOOL);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand l1 = ir_tac_label(&builder);
    TacOperand l2 = ir_tac_label(&builder);
    TacOperand l3 = ir_tac_label(&builder);
    ir_emit_const(&builder, v1, tac_const_bool(true));
    ir_emit_cjmp(&builder, v1, l1, l2);
    ir_emit_label(&builder, l1);
    ir_emit_const(&builder, v2, tac_const_int(1));
    ir_emit_jmp(&builder, l3);
    ir_emit_label(&builder, l2);
    ir_emit_const(&builder, v2, tac_const_int(2));
    ir_emit_label(&builder, l3);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(report->rounds >= 1);

    /* 对优化结果再次优化：一轮内不再有变化，输出完全一致 */
    TacProgram *optimized2 = NULL;
    OptimizationReport *report2 = NULL;
    CHECK(ir_optimize_and_check(optimized, &optimized2, &report2));
    CHECK(report2->rounds == 1);
    char *first = ir_tac_text(optimized);
    char *second = ir_tac_text(optimized2);
    CHECK_STR_EQ(first, second);
    free(first);
    free(second);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    tac_program_destroy(optimized2);
    free(optimized2);
    free(report2);
    ir_tac_destroy(&builder);
}

/* 专项 14 + 错误位置保持：优化后溢出错误位置不变 */
static void test_overflow_position_preserved(void) {
    AstNode *add_expr = ir_binary(AST_BIN_ADD,
                                  ir_var("a", MINIC_TYPE_INT),
                                  ir_int(1));
    ir_set_span(add_expr, 2, 9, 6);
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(2147483647)),
        ir_assign("a", add_expr),
    };
    TacProgram *tac = generate_tac(ir_program(ir_block(items, 2)));
    if (!tac)
        return;

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(tac, &optimized, &report));
    CHECK(ir_tac_contains(optimized, "2147483647 + 1"));
    IrExecResult before = ir_execute(tac, MAX_STEPS);
    IrExecResult after = ir_execute(optimized, MAX_STEPS);
    CHECK(!before.ok && strcmp(before.error_kind, "integer-overflow") == 0);
    CHECK(before.error_line == 2 && before.error_column == 9);
    CHECK(ir_exec_equal(&before, &after, tac));
    ir_exec_result_free(&before);
    ir_exec_result_free(&after);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    tac_program_destroy(tac);
    free(tac);
}

/* 统计输出可序列化 */
static void test_report_json(void) {
    OptimizationReport report;
    memset(&report, 0, sizeof(report));
    report.instructions_before = 9;
    report.instructions_after = 4;
    report.blocks_before = 3;
    report.blocks_after = 2;
    report.constant_folds = 5;
    report.constant_propagations = 6;
    report.branches_simplified = 1;
    report.unreachable_blocks_removed = 1;
    report.dead_temporary_instructions_removed = 2;
    report.rounds = 3;
    FILE *file = tmpfile();
    CHECK(file != NULL);
    optimization_report_print_json(&report, file);
    rewind(file);
    char buffer[1024];
    size_t n = fread(buffer, 1, sizeof(buffer) - 1, file);
    buffer[n] = '\0';
    fclose(file);
    CHECK(strstr(buffer, "\"constant_folds\": 5") != NULL);
    CHECK(strstr(buffer, "\"rounds\": 3") != NULL);
    CHECK(strstr(buffer, "\"dead_temporary_instructions_removed\": 2") != NULL);
}

static void test_builtin_io_side_effects_preserved(void) {
    /* read_byte 结果不再被引用时，读入指令仍必须保留 */
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_read_byte()),
    };
    TacProgram *tac = gen_block(items, 1);
    if (!tac)
        return;
    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(tac, &optimized, &report));
    CHECK(ir_tac_contains(optimized, "ReadByte()"));
    free(report);
    tac_program_destroy(optimized);
    free(optimized);
    tac_program_destroy(tac);
    free(tac);
}

static void test_memory_operations_not_propagated(void) {
    /* store 一个已知常量后 load 同一地址：不得做内存常量传播 */
    AstNode *items[] = {
        ir_store(ir_int(2), ir_int(5)),
        ir_decl("b", MINIC_TYPE_INT, ir_load(ir_int(2))),
        ir_print_int(ir_var("b", MINIC_TYPE_INT)),
    };
    TacProgram *tac = gen_block(items, 3);
    if (!tac)
        return;
    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(tac, &optimized, &report));
    CHECK(ir_tac_contains(optimized, "StoreMem(2, 5)"));
    CHECK(ir_tac_contains(optimized, "LoadMem(2)"));
    /* 优化前后行为等价：输出仍为 5 */
    ir_set_input(NULL, 0);
    IrExecResult before = ir_execute(tac, 10000);
    IrExecResult after = ir_execute(optimized, 10000);
    CHECK(before.ok && after.ok);
    CHECK(after.output_count == 1 && after.output_values[0] == 5);
    CHECK(ir_exec_equal(&before, &after, tac));
    ir_exec_result_free(&before);
    ir_exec_result_free(&after);
    free(report);
    tac_program_destroy(optimized);
    free(optimized);
    tac_program_destroy(tac);
    free(tac);
}

static void test_builtin_io_order_and_output_preserved(void) {
    /* write_byte/store/printi 交错：优化后顺序与输出序列不变 */
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_read_byte()),
        ir_write_byte(ir_var("a", MINIC_TYPE_INT)),
        ir_store(ir_var("a", MINIC_TYPE_INT),
                 ir_binary(AST_BIN_ADD, ir_var("a", MINIC_TYPE_INT),
                           ir_int(3))),
        ir_decl("b", MINIC_TYPE_INT,
                ir_load(ir_var("a", MINIC_TYPE_INT))),
        ir_write_byte(ir_var("b", MINIC_TYPE_INT)),
        ir_print_int(ir_var("b", MINIC_TYPE_INT)),
    };
    int32_t input[] = { 65 };
    TacProgram *tac = gen_block(items, 6);
    if (!tac)
        return;
    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(tac, &optimized, &report));

    /* 优化后文本中 WriteByte 先于 StoreMem 先于 PrintInt */
    char *text = ir_tac_text(optimized);
    char *p_write = strstr(text, "WriteByte");
    char *p_store = strstr(text, "StoreMem");
    char *p_print = strstr(text, "PrintInt");
    CHECK(p_write != NULL && p_store != NULL && p_print != NULL);
    CHECK(p_write < p_store && p_store < p_print);
    free(text);

    ir_set_input(input, 1);
    IrExecResult before = ir_execute(tac, 10000);
    IrExecResult after = ir_execute(optimized, 10000);
    CHECK(before.ok && after.ok);
    CHECK(after.output_count == 3);
    CHECK(after.output_values[0] == 65);
    CHECK(after.output_values[1] == 68);
    CHECK(after.output_values[2] == 68);
    CHECK(ir_exec_equal(&before, &after, tac));
    ir_exec_result_free(&before);
    ir_exec_result_free(&after);
    ir_set_input(NULL, 0);
    free(report);
    tac_program_destroy(optimized);
    free(optimized);
    tac_program_destroy(tac);
    free(tac);
}

static void test_executor_builtin_io(void) {
    /* 解释器支持 read_byte（含 EOF）与内存读写（含越界报错） */
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_read_byte()),
        ir_decl("eof", MINIC_TYPE_INT, ir_read_byte()),
        ir_store(ir_int(1), ir_var("a", MINIC_TYPE_INT)),
        ir_decl("b", MINIC_TYPE_INT, ir_load(ir_int(1))),
        ir_print_bool(ir_binary(AST_BIN_EQ,
                                ir_var("eof", MINIC_TYPE_INT), ir_int(-1))),
    };
    TacProgram *tac = gen_block(items, 5);
    if (!tac)
        return;
    int32_t input[] = { 200 };
    ir_set_input(input, 1);
    IrExecResult result = ir_execute(tac, 10000);
    CHECK(result.ok);
    CHECK(result.output_count == 1 && result.output_values[0] == 1);
    bool found = false;
    CHECK(ir_exec_var(&result, tac, 3, &found) == 200 && found);
    ir_exec_result_free(&result);

    /* 无输入时 read_byte 返回 -1 */
    ir_set_input(NULL, 0);
    result = ir_execute(tac, 10000);
    CHECK(result.ok);
    CHECK(ir_exec_var(&result, tac, 2, &found) == -1 && found);
    ir_exec_result_free(&result);

    /* 越界地址报 bad-address */
    {
        AstNode *bad[] = {
            ir_decl("a", MINIC_TYPE_INT, ir_load(ir_int(-1))),
        };
        TacProgram *bad_tac = gen_block(bad, 1);
        if (bad_tac) {
            IrExecResult bad_result = ir_execute(bad_tac, 10000);
            CHECK(!bad_result.ok);
            CHECK_STR_EQ("bad-address", bad_result.error_kind);
            ir_exec_result_free(&bad_result);
            tac_program_destroy(bad_tac);
            free(bad_tac);
        }
    }
    ir_set_input(NULL, 0);
    tac_program_destroy(tac);
    free(tac);
}

static void test_bool_eq_dead_cmp_and_copy_const(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    TacOperand v1 = ir_tac_var(&builder, MINIC_TYPE_INT);
    TacOperand v2 = ir_tac_var(&builder, MINIC_TYPE_BOOL);
    TacOperand v3 = ir_tac_var(&builder, MINIC_TYPE_BOOL);
    TacOperand t_dead_cmp = ir_tac_temp(&builder, MINIC_TYPE_BOOL);
    TacOperand t_eq = ir_tac_temp(&builder, MINIC_TYPE_BOOL);
    ir_emit_bin(&builder, t_dead_cmp, TAC_OP_LT, v1, tac_const_int(10));
    ir_emit_const(&builder, v2, tac_const_bool(true));
    ir_emit_bin(&builder, t_eq, TAC_OP_EQ, v2, tac_const_bool(false));
    ir_emit_copy(&builder, v3, t_eq);

    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    CHECK(ir_optimize_and_check(&builder.prog, &optimized, &report));
    CHECK(!ir_tac_contains(optimized, "< 10"));
    CHECK(report->dead_temporary_instructions_removed >= 1);
    CHECK(optimized->instruction_count == 2);
    CHECK(optimized->instructions[1].opcode == TAC_INSN_CONST);
    CHECK(optimized->instructions[1].op1.kind == TAC_OPERAND_CONST_BOOL);
    CHECK(optimized->instructions[1].op1.as.bool_value == false);
    check_equivalence(&builder.prog, optimized);
    tac_program_destroy(optimized);
    free(optimized);
    free(report);
    ir_tac_destroy(&builder);
}

int main(void) {
    test_constant_folding();
    test_cross_block_propagation();
    test_join_same_constant();
    test_join_different_constants();
    test_loop_variable_not_constant();
    test_branch_simplification_and_unreachable();
    test_div_zero_in_unreachable_branch();
    test_div_zero_kept_with_position();
    test_dead_overflowing_arithmetic_kept();
    test_dead_temporary_removed();
    test_source_variable_writes_kept();
    test_short_circuit_equivalence();
    test_fixpoint();
    test_overflow_position_preserved();
    test_builtin_io_side_effects_preserved();
    test_memory_operations_not_propagated();
    test_builtin_io_order_and_output_preserved();
    test_executor_builtin_io();
    test_bool_eq_dead_cmp_and_copy_const();
    test_report_json();
    return ir_test_summary() ? 1 : 0;
}

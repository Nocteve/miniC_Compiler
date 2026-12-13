/* TAC 生成器单元测试：指令形式、命名、控制流形状、短路求值、错误位置。
 * AST 由真实 ast.h 构造器生成，经真实 semantic_analyze 标注后翻译。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ir_support.h"

static TacProgram *generate_ok(AstProgram *program) {
    SemanticInfo *semantic = ir_semantic(program);
    if (!semantic)
        return NULL;
    DiagnosticList diagnostics;
    ir_diag_init(&diagnostics);
    TacProgram *tac = NULL;
    bool ok = tac_generate(program, semantic, &tac, &diagnostics);
    CHECK(ok);
    CHECK(diag_count(&diagnostics) == 0);
    return tac;
}

static void test_default_initialization(void) {
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, NULL),
        ir_decl("flag", MINIC_TYPE_BOOL, NULL),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 2)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = 0\nv2 = false\n", text);
    free(text);
    CHECK(tac->variable_count == 2);
    CHECK(tac->variables[0].main_outer);
    CHECK(tac->variables[0].type == MINIC_TYPE_INT);
    tac_program_destroy(tac);
    free(tac);
}

static void test_binary_and_copy(void) {
    /* int b = 0; int a = b + 1; —— 规格 4.2 / 4.4 的示例形状 */
    AstNode *items[] = {
        ir_decl("b", MINIC_TYPE_INT, ir_int(0)),
        ir_decl("a", MINIC_TYPE_INT,
                ir_binary(AST_BIN_ADD, ir_var("b", MINIC_TYPE_INT), ir_int(1))),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 2)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = 0\nt1 = v1 + 1\nv2 = t1\n", text);
    free(text);
    CHECK(tac->temporary_count == 1);
    CHECK(tac->temporary_types[0] == MINIC_TYPE_INT);
    CHECK(tac->instructions[1].instruction_id == 2);
    tac_program_destroy(tac);
    free(tac);
}

static void test_bool_equality(void) {
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_decl("b", MINIC_TYPE_BOOL, ir_bool(false)),
        ir_decl("same", MINIC_TYPE_BOOL,
                ir_binary(AST_BIN_EQ, ir_var("a", MINIC_TYPE_BOOL),
                          ir_var("b", MINIC_TYPE_BOOL))),
        ir_decl("different", MINIC_TYPE_BOOL,
                ir_binary(AST_BIN_NE, ir_var("a", MINIC_TYPE_BOOL),
                          ir_var("b", MINIC_TYPE_BOOL))),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 4)));
    if (!tac)
        return;
    CHECK(tac->temporary_count == 2);
    CHECK(tac->temporary_types[0] == MINIC_TYPE_BOOL);
    CHECK(tac->temporary_types[1] == MINIC_TYPE_BOOL);
    CHECK(tac->instructions[2].operator == TAC_OP_EQ);
    CHECK(tac->instructions[4].operator == TAC_OP_NE);
    tac_program_destroy(tac);
    free(tac);
}

static void test_evaluation_order(void) {
    /* int a = 1; int b = 2; int c = a + b * 2; —— 先左后右 */
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(1)),
        ir_decl("b", MINIC_TYPE_INT, ir_int(2)),
        ir_decl("c", MINIC_TYPE_INT,
                ir_binary(AST_BIN_ADD,
                          ir_var("a", MINIC_TYPE_INT),
                          ir_binary(AST_BIN_MUL,
                                    ir_var("b", MINIC_TYPE_INT),
                                    ir_int(2)))),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 3)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = 1\nv2 = 2\nt1 = v2 * 2\nt2 = v1 + t1\nv3 = t2\n", text);
    free(text);
    tac_program_destroy(tac);
    free(tac);
}

static void test_if_else(void) {
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(1)),
        ir_decl("c", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_if(ir_var("c", MINIC_TYPE_BOOL),
              ir_block2(ir_assign("a", ir_int(2)), NULL),
              ir_block2(ir_assign("a", ir_int(3)), NULL)),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 3)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    /* 规格 4.6 的控制流形状 */
    CHECK_STR_EQ("v1 = 1\nv2 = true\n"
                 "Cjmp(v2, L1, L2)\n"
                 "Label L1\n"
                 "v1 = 2\n"
                 "Jmp L3\n"
                 "Label L2\n"
                 "v1 = 3\n"
                 "Label L3\n", text);
    free(text);
    tac_program_destroy(tac);
    free(tac);
}

static void test_if_without_else(void) {
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(1)),
        ir_decl("c", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_if(ir_var("c", MINIC_TYPE_BOOL),
              ir_block2(ir_assign("a", ir_int(2)), NULL),
              NULL),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 3)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = 1\nv2 = true\n"
                 "Cjmp(v2, L1, L2)\n"
                 "Label L1\n"
                 "v1 = 2\n"
                 "Label L2\n", text);
    free(text);
    tac_program_destroy(tac);
    free(tac);
}

static void test_while(void) {
    AstNode *items[] = {
        ir_decl("n", MINIC_TYPE_INT, ir_int(5)),
        ir_while(ir_binary(AST_BIN_GT, ir_var("n", MINIC_TYPE_INT), ir_int(0)),
                 ir_block2(ir_assign("n",
                                     ir_binary(AST_BIN_SUB,
                                               ir_var("n", MINIC_TYPE_INT),
                                               ir_int(1))), NULL)),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 2)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    /* 规格 4.7 的控制流形状 */
    CHECK_STR_EQ("v1 = 5\n"
                 "Label L1\n"
                 "t1 = v1 > 0\n"
                 "Cjmp(t1, L2, L3)\n"
                 "Label L2\n"
                 "t2 = v1 - 1\n"
                 "v1 = t2\n"
                 "Jmp L1\n"
                 "Label L3\n", text);
    free(text);
    tac_program_destroy(tac);
    free(tac);
}

static void test_short_circuit_and(void) {
    /* bool a = true; bool b = false; bool c = a && b; —— 规格 5.1 */
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_decl("b", MINIC_TYPE_BOOL, ir_bool(false)),
        ir_decl("c", MINIC_TYPE_BOOL,
                ir_binary(AST_BIN_AND,
                          ir_var("a", MINIC_TYPE_BOOL),
                          ir_var("b", MINIC_TYPE_BOOL))),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 3)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = true\nv2 = false\n"
                 "t1 = false\n"
                 "Cjmp(v1, L1, L2)\n"
                 "Label L1\n"
                 "t1 = v2\n"
                 "Label L2\n"
                 "v3 = t1\n", text);
    free(text);
    CHECK(tac->temporary_types[0] == MINIC_TYPE_BOOL);
    tac_program_destroy(tac);
    free(tac);
}

static void test_short_circuit_or(void) {
    /* bool a = false; bool b = true; bool c = a || b; —— 规格 5.2 */
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_BOOL, ir_bool(false)),
        ir_decl("b", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_decl("c", MINIC_TYPE_BOOL,
                ir_binary(AST_BIN_OR,
                          ir_var("a", MINIC_TYPE_BOOL),
                          ir_var("b", MINIC_TYPE_BOOL))),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 3)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = false\nv2 = true\n"
                 "t1 = true\n"
                 "Cjmp(v1, L2, L1)\n"
                 "Label L1\n"
                 "t1 = v2\n"
                 "Label L2\n"
                 "v3 = t1\n", text);
    free(text);
    tac_program_destroy(tac);
    free(tac);
}

static void test_nested_short_circuit(void) {
    /* bool c = (a && b) || d; —— 内层短路递归生成，仍返回结果临时变量（规格 5.3） */
    AstNode *inner = ir_binary(AST_BIN_AND,
                               ir_var("a", MINIC_TYPE_BOOL),
                               ir_var("b", MINIC_TYPE_BOOL));
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_BOOL, ir_bool(false)),
        ir_decl("b", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_decl("d", MINIC_TYPE_BOOL, ir_bool(true)),
        ir_decl("c", MINIC_TYPE_BOOL,
                ir_binary(AST_BIN_OR, inner, ir_var("d", MINIC_TYPE_BOOL))),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 4)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    /* 外层 ||：t1 = true; Cjmp(t2, L2, L1)；内层 &&：t2 = false; Cjmp(v1, L3, L4) */
    CHECK(strstr(text, "t1 = true\n") != NULL);
    CHECK(strstr(text, "t2 = false\n") != NULL);
    CHECK(strstr(text, "Cjmp(v1, L3, L4)\n") != NULL);
    CHECK(strstr(text, "Cjmp(t2, L2, L1)\n") != NULL);
    CHECK(strstr(text, "Label L1\n") != NULL);
    CHECK(strstr(text, "v4 = t1\n") != NULL);
    free(text);
    tac_program_destroy(tac);
    free(tac);
}

static void test_scope_unique_names(void) {
    /* int a = 1; { int a = 2; a = a + 1; } a = a + 10; —— 两个 a 是不同实体 */
    AstNode *inner_items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(2)),
        ir_assign("a", ir_binary(AST_BIN_ADD,
                                 ir_var("a", MINIC_TYPE_INT), ir_int(1))),
    };
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(1)),
        ir_block(inner_items, 2),
        ir_assign("a", ir_binary(AST_BIN_ADD,
                                 ir_var("a", MINIC_TYPE_INT), ir_int(10))),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 3)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = 1\n"
                 "v2 = 2\n"
                 "t1 = v2 + 1\n"
                 "v2 = t1\n"
                 "t2 = v1 + 10\n"
                 "v1 = t2\n", text);
    free(text);
    /* 内层变量不是 main 最外层作用域 */
    CHECK(!tac->variables[1].main_outer);
    CHECK(tac->variables[1].scope_id != tac->variables[0].scope_id);
    tac_program_destroy(tac);
    free(tac);
}

static void test_shadow_init_uses_outer(void) {
    /* int a = 1; { int a = a + 1; } —— 初始化表达式中的 a 指向外层（规格 6.6） */
    AstNode *inner_items[] = {
        ir_decl("a", MINIC_TYPE_INT,
                ir_binary(AST_BIN_ADD, ir_var("a", MINIC_TYPE_INT), ir_int(1))),
    };
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(1)),
        ir_block(inner_items, 1),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 2)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = 1\nt1 = v1 + 1\nv2 = t1\n", text);
    free(text);
    tac_program_destroy(tac);
    free(tac);
}

static void test_unary(void) {
    AstNode *neg = ir_unary(AST_UNARY_NEG, ir_var("a", MINIC_TYPE_INT));
    AstNode *not_node = ir_unary(AST_UNARY_NOT,
                                 ir_binary(AST_BIN_GT,
                                           ir_var("a", MINIC_TYPE_INT),
                                           ir_var("b", MINIC_TYPE_INT)));
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(3)),
        ir_decl("b", MINIC_TYPE_INT, ir_int(4)),
        ir_decl("c", MINIC_TYPE_INT, neg),
        ir_decl("d", MINIC_TYPE_BOOL, not_node),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 4)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("v1 = 3\nv2 = 4\n"
                 "t1 = -v1\n"
                 "v3 = t1\n"
                 "t2 = v1 > v2\n"
                 "t3 = !t2\n"
                 "v4 = t3\n", text);
    free(text);
    tac_program_destroy(tac);
    free(tac);
}

static void test_error_positions(void) {
    /* 除零与溢出的 TAC 指令必须携带对应源表达式位置 */
    AstNode *div_expr = ir_binary(AST_BIN_DIV,
                                  ir_var("b", MINIC_TYPE_INT),
                                  ir_var("a", MINIC_TYPE_INT));
    ir_set_span(div_expr, 4, 13, 5);
    AstNode *add_expr = ir_binary(AST_BIN_ADD,
                                  ir_var("a", MINIC_TYPE_INT),
                                  ir_int(1));
    ir_set_span(add_expr, 5, 9, 5);
    AstNode *items[] = {
        ir_decl("b", MINIC_TYPE_INT, ir_int(10)),
        ir_decl("a", MINIC_TYPE_INT, ir_int(0)),
        ir_decl("c", MINIC_TYPE_INT, div_expr),
        ir_assign("a", add_expr),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 4)));
    if (!tac)
        return;
    const TacInstruction *div_insn = NULL, *add_insn = NULL;
    for (size_t i = 0; i < tac->instruction_count; i++) {
        const TacInstruction *insn = &tac->instructions[i];
        if (insn->opcode == TAC_INSN_BINARY && insn->operator == TAC_OP_DIV)
            div_insn = insn;
        if (insn->opcode == TAC_INSN_BINARY && insn->operator == TAC_OP_ADD)
            add_insn = insn;
    }
    CHECK(div_insn != NULL && div_insn->span.line == 4 && div_insn->span.column == 13);
    CHECK(add_insn != NULL && add_insn->span.line == 5 && add_insn->span.column == 9);
    tac_program_destroy(tac);
    free(tac);
}

static void test_builtin_io_generation(void) {
    /* 字节控制台与内存访问内建的 TAC 形状：
     * int a = read_byte(); int addr = 1;
     * write_byte(a + 1); store(addr, a * 2);
     * a = load(addr); printi(a); printb(a > 0); */
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_read_byte()),
        ir_decl("addr", MINIC_TYPE_INT, ir_int(1)),
        ir_write_byte(ir_binary(AST_BIN_ADD,
                                ir_var("a", MINIC_TYPE_INT), ir_int(1))),
        ir_store(ir_var("addr", MINIC_TYPE_INT),
                 ir_binary(AST_BIN_MUL, ir_var("a", MINIC_TYPE_INT),
                           ir_int(2))),
        ir_assign("a", ir_load(ir_var("addr", MINIC_TYPE_INT))),
        ir_print_int(ir_var("a", MINIC_TYPE_INT)),
        ir_print_bool(ir_binary(AST_BIN_GT, ir_var("a", MINIC_TYPE_INT),
                                ir_int(0))),
    };
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 7)));
    if (!tac)
        return;
    char *text = ir_tac_text(tac);
    CHECK_STR_EQ("t1 = ReadByte()\n"
                 "v1 = t1\n"
                 "v2 = 1\n"
                 "t2 = v1 + 1\n"
                 "WriteByte(t2)\n"
                 "t3 = v1 * 2\n"
                 "StoreMem(v2, t3)\n"
                 "t4 = LoadMem(v2)\n"
                 "v1 = t4\n"
                 "PrintInt(v1)\n"
                 "t5 = v1 > 0\n"
                 "PrintBool(t5)\n",
                 text);
    free(text);
    CHECK(tac->temporary_count == 5);
    tac_program_destroy(tac);
    free(tac);
}

static void test_builtin_io_error_positions(void) {
    /* 内建语句生成的指令继承语句源位置 */
    AstNode *stmt = ir_write_byte(ir_var("a", MINIC_TYPE_INT));
    AstNode *items[] = {
        ir_decl("a", MINIC_TYPE_INT, ir_int(7)),
        stmt,
    };
    ir_set_span(stmt, 3, 5, 13);
    TacProgram *tac = generate_ok(ir_program(ir_block(items, 2)));
    if (!tac)
        return;
    const TacInstruction *write_insn = NULL;
    for (size_t i = 0; i < tac->instruction_count; i++) {
        if (tac->instructions[i].opcode == TAC_INSN_WRITE_BYTE)
            write_insn = &tac->instructions[i];
    }
    CHECK(write_insn != NULL);
    CHECK(write_insn->span.line == 3 && write_insn->span.column == 5);
    tac_program_destroy(tac);
    free(tac);
}

static void test_validation_rejects_bad_program(void) {
    IrTacBuilder builder;
    ir_tac_init(&builder);
    /* 非法：赋值目标是常量 */
    ir_emit_const(&builder, tac_const_int(1), tac_const_int(2));
    DiagnosticList diagnostics;
    ir_diag_init(&diagnostics);
    CHECK(!tac_validate(&builder.prog, &diagnostics));
    CHECK(diag_count(&diagnostics) > 0);
    CHECK(diagnostics.data[0].stage == DIAG_IR);
    ir_tac_destroy(&builder);
}

static void test_validation_builtin_io_types(void) {
    /* PrintBool/StoreMem/LoadMem 的操作数与结果类型受校验约束 */
    {
        IrTacBuilder builder;
        ir_tac_init(&builder);
        TacOperand bool_var = ir_tac_var(&builder, MINIC_TYPE_BOOL);
        TacOperand int_var = ir_tac_var(&builder, MINIC_TYPE_INT);
        TacOperand bool_temp = ir_tac_temp(&builder, MINIC_TYPE_BOOL);
        DiagnosticList diagnostics;

        ir_tac_emit(&builder, TAC_INSN_PRINT_BOOL, 0, int_var,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, TAC_NO_OPERAND, ir_span());
        ir_tac_emit(&builder, TAC_INSN_STORE_MEM, 0, bool_var, int_var,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, ir_span());
        ir_tac_emit(&builder, TAC_INSN_LOAD_MEM, 0, int_var,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, bool_temp, ir_span());

        ir_diag_init(&diagnostics);
        CHECK(!tac_validate(&builder.prog, &diagnostics));
        CHECK(diag_count(&diagnostics) == 3);
        ir_tac_destroy(&builder);
    }
    /* 类型匹配的内建指令通过校验 */
    {
        IrTacBuilder builder;
        ir_tac_init(&builder);
        TacOperand bool_var = ir_tac_var(&builder, MINIC_TYPE_BOOL);
        TacOperand int_var = ir_tac_var(&builder, MINIC_TYPE_INT);
        TacOperand int_temp = ir_tac_temp(&builder, MINIC_TYPE_INT);
        DiagnosticList diagnostics;

        ir_tac_emit(&builder, TAC_INSN_READ_BYTE, 0,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, TAC_NO_OPERAND,
                    int_temp, ir_span());
        ir_tac_emit(&builder, TAC_INSN_WRITE_BYTE, 0, int_var,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, TAC_NO_OPERAND, ir_span());
        ir_tac_emit(&builder, TAC_INSN_LOAD_MEM, 0, int_var,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, int_temp, ir_span());
        ir_tac_emit(&builder, TAC_INSN_STORE_MEM, 0, int_var, int_temp,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, ir_span());
        ir_tac_emit(&builder, TAC_INSN_PRINT_INT, 0, int_var,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, TAC_NO_OPERAND, ir_span());
        ir_tac_emit(&builder, TAC_INSN_PRINT_BOOL, 0, bool_var,
                    TAC_NO_OPERAND, TAC_NO_OPERAND, TAC_NO_OPERAND, ir_span());

        ir_diag_init(&diagnostics);
        CHECK(tac_validate(&builder.prog, &diagnostics));
        CHECK(diag_count(&diagnostics) == 0);
        ir_tac_destroy(&builder);
    }
}

int main(void) {
    test_default_initialization();
    test_binary_and_copy();
    test_bool_equality();
    test_evaluation_order();
    test_if_else();
    test_if_without_else();
    test_while();
    test_short_circuit_and();
    test_short_circuit_or();
    test_nested_short_circuit();
    test_scope_unique_names();
    test_shadow_init_uses_outer();
    test_unary();
    test_error_positions();
    test_builtin_io_generation();
    test_builtin_io_error_positions();
    test_validation_builtin_io_types();
    test_validation_rejects_bad_program();
    return ir_test_summary() ? 1 : 0;
}

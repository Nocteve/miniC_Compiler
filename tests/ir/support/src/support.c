#include "ir_support.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int ir_checks_run = 0;
int ir_checks_failed = 0;

void ir_check_impl(bool cond, const char *expr, const char *file, int line) {
    ir_checks_run++;
    if (!cond) {
        ir_checks_failed++;
        printf("FAIL %s:%d: %s\n", file, line, expr);
    }
}

void ir_check_str_impl(const char *expected, const char *actual,
                       const char *file, int line) {
    ir_checks_run++;
    if (strcmp(expected, actual) != 0) {
        ir_checks_failed++;
        printf("FAIL %s:%d: 字符串不相等\n--- 期望 ---\n%s\n--- 实际 ---\n%s\n",
               file, line, expected, actual);
    }
}

int ir_test_summary(void) {
    printf("检查 %d 项，失败 %d 项\n", ir_checks_run, ir_checks_failed);
    return ir_checks_failed;
}

/* ---------------- 编译会话与诊断 ---------------- */

static Compilation *shared_compilation = NULL;

Compilation *ir_compilation(void) {
    if (!shared_compilation)
        shared_compilation = compilation_create("test.mc", "");
    return shared_compilation;
}

void ir_diag_init(DiagnosticList *list) {
    diag_list_init(list, ir_compilation());
}

SourceSpan ir_span(void) {
    SourceSpan span = { "test.mc", 1, 1, 0, 1 };
    return span;
}

SourceSpan ir_span_at(uint32_t line, uint32_t column, uint32_t length) {
    SourceSpan span = { "test.mc", line, column, 0, length };
    return span;
}

/* ---------------- AST 构造封装（真实 ast.h 构造器） ---------------- */

static AstContext *ir_ctx = NULL;

static AstContext *ctx(void) {
    if (!ir_ctx)
        ir_ctx = ast_context_new();
    return ir_ctx;
}

AstNode *ir_int(int32_t value) {
    return (AstNode *)ast_int_literal_new(ctx(), value, ir_span());
}

AstNode *ir_bool(bool value) {
    return (AstNode *)ast_bool_literal_new(ctx(), value, ir_span());
}

AstNode *ir_var(const char *name, MinicType type) {
    (void)type; /* 类型由语义分析标注 */
    return (AstNode *)ast_identifier_new(ctx(), name, ir_span(), ir_span());
}

AstNode *ir_unary(AstUnaryOp op, AstNode *operand) {
    return (AstNode *)ast_unary_new(ctx(), op, operand, ir_span());
}

AstNode *ir_binary(AstBinaryOp op, AstNode *lhs, AstNode *rhs) {
    return (AstNode *)ast_binary_new(ctx(), op, lhs, rhs, ir_span());
}

static AstType to_ast_type(MinicType type) {
    return type == MINIC_TYPE_BOOL ? AST_TYPE_BOOL : AST_TYPE_INT;
}

AstNode *ir_decl(const char *name, MinicType type, AstNode *init) {
    return (AstNode *)ast_declaration_new(ctx(), to_ast_type(type), name,
                                          ir_span(), init, ir_span());
}

AstNode *ir_assign(const char *name, AstNode *value) {
    return (AstNode *)ast_assign_new(ctx(), name, ir_span(), value, ir_span());
}

AstNode *ir_if(AstNode *cond, AstNode *then_stmt, AstNode *else_stmt) {
    return (AstNode *)ast_if_new(ctx(), cond, then_stmt, else_stmt, ir_span());
}

AstNode *ir_while(AstNode *cond, AstNode *body) {
    return (AstNode *)ast_while_new(ctx(), cond, body, ir_span());
}

AstNode *ir_read_byte(void) {
    return (AstNode *)ast_read_byte_new(ctx(), ir_span());
}

AstNode *ir_load(AstNode *address) {
    return (AstNode *)ast_load_new(ctx(), address, ir_span());
}

AstNode *ir_write_byte(AstNode *value) {
    return (AstNode *)ast_write_byte_new(ctx(), value, ir_span());
}

AstNode *ir_store(AstNode *address, AstNode *value) {
    return (AstNode *)ast_store_new(ctx(), address, value, ir_span());
}

AstNode *ir_print_int(AstNode *value) {
    return (AstNode *)ast_print_int_new(ctx(), value, ir_span());
}

AstNode *ir_print_bool(AstNode *value) {
    return (AstNode *)ast_print_bool_new(ctx(), value, ir_span());
}

AstNode *ir_block(AstNode **items, size_t count) {
    return (AstNode *)ast_block_new(ctx(), items, count, ir_span());
}

AstNode *ir_block2(AstNode *first, ...) {
    AstNode *items[64];
    size_t count = 0;
    va_list args;
    va_start(args, first);
    for (AstNode *item = first; item && count < 64; item = va_arg(args, AstNode *))
        items[count++] = item;
    va_end(args);
    /* ast_block_new 只保存指针不复制，必须堆分配 */
    AstNode **copy = malloc(count * sizeof(AstNode *));
    memcpy(copy, items, count * sizeof(AstNode *));
    return ir_block(copy, count);
}

AstProgram *ir_program(AstNode *main_block) {
    return ast_program_new(ctx(), (AstBlock *)main_block, ir_span());
}

void ir_set_span(AstNode *node, uint32_t line, uint32_t column, uint32_t length) {
    node->span = ir_span_at(line, column, length);
}

SemanticInfo *ir_semantic(AstProgram *program) {
    ast_number_nodes(program);
    DiagnosticList diagnostics;
    ir_diag_init(&diagnostics);
    SemanticInfo *info = NULL;
    bool ok = semantic_analyze(program, &info, &diagnostics);
    if (!ok || diag_count(&diagnostics) > 0) {
        for (size_t i = 0; i < diag_count(&diagnostics); i++)
            printf("语义诊断: %s\n", diagnostics.data[i].message);
        ir_check_impl(false, "semantic_analyze 成功", __FILE__, __LINE__);
        return NULL;
    }
    return info;
}

/* ---------------- TAC 构造器 ---------------- */

void ir_tac_init(IrTacBuilder *builder) {
    tac_program_init(&builder->prog);
}

void ir_tac_destroy(IrTacBuilder *builder) {
    tac_program_destroy(&builder->prog);
}

TacOperand ir_tac_temp(IrTacBuilder *builder, MinicType type) {
    TacProgram *tac = &builder->prog;
    tac->temporary_types = realloc(tac->temporary_types,
                                   (tac->temporary_count + 1) * sizeof(MinicType));
    tac->temporary_types[tac->temporary_count] = type;
    TacOperand temp = tac_temporary((uint32_t)tac->temporary_count);
    tac->temporary_count++;
    return temp;
}

TacOperand ir_tac_label(IrTacBuilder *builder) {
    TacProgram *tac = &builder->prog;
    tac->labels = realloc(tac->labels, (tac->label_count + 1) * sizeof(TacLabel));
    tac->labels[tac->label_count].index = (uint32_t)tac->label_count;
    tac->labels[tac->label_count].span = ir_span();
    TacOperand label = tac_label((uint32_t)tac->label_count);
    tac->label_count++;
    return label;
}

TacOperand ir_tac_var(IrTacBuilder *builder, MinicType type) {
    TacProgram *tac = &builder->prog;
    uint32_t symbol_id = (uint32_t)tac->variable_count + 1;
    tac->variables = realloc(tac->variables,
                             (tac->variable_count + 1) * sizeof(TacVariable));
    TacVariable *variable = &tac->variables[tac->variable_count];
    variable->symbol_id = symbol_id;
    variable->source_name = "v";
    variable->type = type;
    variable->scope_id = 1;
    variable->main_outer = true;
    variable->declaration_span = ir_span();
    tac->variable_count++;
    return tac_variable(symbol_id);
}

void ir_tac_emit(IrTacBuilder *builder, TacOpcode opcode, uint8_t operator,
                 TacOperand op1, TacOperand op2, TacOperand op3,
                 TacOperand result, SourceSpan span) {
    TacProgram *tac = &builder->prog;
    tac->instructions = realloc(tac->instructions,
                                (tac->instruction_count + 1) * sizeof(TacInstruction));
    TacInstruction *insn = &tac->instructions[tac->instruction_count++];
    insn->instruction_id = (uint32_t)tac->instruction_count;
    insn->opcode = opcode;
    insn->operator = operator;
    insn->op1 = op1;
    insn->op2 = op2;
    insn->op3 = op3;
    insn->result = result;
    insn->span = span;
}

void ir_emit_const(IrTacBuilder *b, TacOperand result, TacOperand value) {
    ir_tac_emit(b, TAC_INSN_CONST, 0, value, TAC_NO_OPERAND, TAC_NO_OPERAND,
                result, ir_span());
}

void ir_emit_copy(IrTacBuilder *b, TacOperand result, TacOperand src) {
    ir_tac_emit(b, TAC_INSN_COPY, 0, src, TAC_NO_OPERAND, TAC_NO_OPERAND,
                result, ir_span());
}

void ir_emit_bin(IrTacBuilder *b, TacOperand result, TacBinaryOp op,
                 TacOperand lhs, TacOperand rhs) {
    ir_tac_emit(b, TAC_INSN_BINARY, (uint8_t)op, lhs, rhs, TAC_NO_OPERAND,
                result, ir_span());
}

void ir_emit_unary(IrTacBuilder *b, TacOperand result, TacUnaryOp op,
                   TacOperand operand) {
    ir_tac_emit(b, TAC_INSN_UNARY, (uint8_t)op, operand, TAC_NO_OPERAND,
                TAC_NO_OPERAND, result, ir_span());
}

void ir_emit_cjmp(IrTacBuilder *b, TacOperand cond, TacOperand if_true,
                  TacOperand if_false) {
    ir_tac_emit(b, TAC_INSN_CJMP, 0, cond, if_true, if_false, TAC_NO_OPERAND,
                ir_span());
}

void ir_emit_jmp(IrTacBuilder *b, TacOperand label) {
    ir_tac_emit(b, TAC_INSN_JMP, 0, label, TAC_NO_OPERAND, TAC_NO_OPERAND,
                TAC_NO_OPERAND, ir_span());
}

void ir_emit_label(IrTacBuilder *b, TacOperand label) {
    ir_tac_emit(b, TAC_INSN_LABEL, 0, label, TAC_NO_OPERAND, TAC_NO_OPERAND,
                TAC_NO_OPERAND, ir_span());
}

/* ---------------- TAC 工具 ---------------- */

char *ir_tac_text(const TacProgram *program) {
    size_t size = 1;
    for (size_t i = 0; i < program->instruction_count; i++) {
        char buf[96];
        tac_instruction_to_string(&program->instructions[i], buf, sizeof(buf));
        size += strlen(buf) + 1;
    }
    char *text = malloc(size);
    text[0] = '\0';
    for (size_t i = 0; i < program->instruction_count; i++) {
        char buf[96];
        tac_instruction_to_string(&program->instructions[i], buf, sizeof(buf));
        strcat(text, buf);
        strcat(text, "\n");
    }
    return text;
}

bool ir_tac_contains(const TacProgram *program, const char *substring) {
    char *text = ir_tac_text(program);
    bool found = strstr(text, substring) != NULL;
    free(text);
    return found;
}

bool ir_optimize_and_check(const TacProgram *input, TacProgram **out_optimized,
                           OptimizationReport **out_report) {
    DiagnosticList diagnostics;
    ir_diag_init(&diagnostics);
    TacProgram *optimized = NULL;
    OptimizationReport *report = NULL;
    bool ok = tac_optimize(input, &optimized, &report, &diagnostics);
    if (!ok) {
        printf("优化失败：%s\n",
               diag_count(&diagnostics) ? diagnostics.data[0].message : "?");
        ir_check_impl(false, "tac_optimize 成功", __FILE__, __LINE__);
        return false;
    }
    ir_check_impl(diag_count(&diagnostics) == 0, "优化无诊断", __FILE__, __LINE__);
    ir_check_impl(tac_validate(optimized, &diagnostics), "优化后 TAC 合法",
                  __FILE__, __LINE__);
    Cfg *cfg = NULL;
    ir_check_impl(cfg_build(optimized, &cfg, &diagnostics), "优化后 CFG 可构建",
                  __FILE__, __LINE__);
    if (cfg)
        cfg_destroy(cfg);
    *out_optimized = optimized;
    *out_report = report;
    return ok;
}

/* ---------------- TAC 参考解释器 ---------------- */

/* read_byte 的脚本化输入；NULL 表示立即返回 EOF（-1）。 */
static const int32_t *ir_input_values = NULL;
static size_t ir_input_count = 0;

void ir_set_input(const int32_t *values, size_t count) {
    ir_input_values = values;
    ir_input_count = count;
}

/* 解释器内存：按 32 位字编址，每次执行前清零。 */
#define IR_MEM_WORDS 4096
static int32_t ir_memory[IR_MEM_WORDS];

static bool value_slot(const TacProgram *tac, const TacOperand *operand,
                       size_t *out_slot) {
    if (operand->kind == TAC_OPERAND_TEMPORARY) {
        *out_slot = tac->variable_count + operand->as.index;
        return true;
    }
    if (operand->kind == TAC_OPERAND_VARIABLE) {
        *out_slot = operand->as.index - 1;
        return true;
    }
    return false;
}

static bool ir_output_push(int32_t **outputs, size_t *count, size_t *capacity,
                           int32_t value) {
    if (*count == *capacity) {
        size_t new_cap = *capacity == 0 ? 16 : *capacity * 2;
        int32_t *grown = realloc(*outputs, new_cap * sizeof(int32_t));
        if (!grown)
            return false;
        *outputs = grown;
        *capacity = new_cap;
    }
    (*outputs)[(*count)++] = value;
    return true;
}

IrExecResult ir_execute(const TacProgram *program, int64_t max_steps) {
    IrExecResult result;
    memset(&result, 0, sizeof(result));
    result.ok = true;
    result.var_values = calloc(program->variable_count ? program->variable_count : 1,
                               sizeof(int32_t));
    size_t slots = program->variable_count + program->temporary_count;
    int32_t *values = calloc(slots ? slots : 1, sizeof(int32_t));
    memset(ir_memory, 0, sizeof(ir_memory));
    size_t input_pos = 0;

    /* 输出序列（WriteByte/PrintInt 的值、PrintBool 的 0/1） */
    int32_t *outputs = NULL;
    size_t output_count = 0, output_capacity = 0;

    /* 标号 -> 指令下标 */
    size_t *label_target = malloc((program->label_count ? program->label_count : 1) *
                                  sizeof(size_t));
    for (size_t i = 0; i < program->label_count; i++)
        label_target[i] = SIZE_MAX;
    for (size_t i = 0; i < program->instruction_count; i++) {
        const TacInstruction *insn = &program->instructions[i];
        if (insn->opcode == TAC_INSN_LABEL)
            label_target[insn->op1.as.index] = i;
    }

    int64_t steps = 0;
    size_t pc = 0;
    while (pc < program->instruction_count) {
        if (steps >= max_steps) {
            result.ok = false;
            result.error_kind = "step-limit";
            break;
        }
        const TacInstruction *insn = &program->instructions[pc];
        if (insn->opcode == TAC_INSN_LABEL) {
            pc++;
            continue; /* 标号不计步 */
        }
        steps++;
        int64_t wide;
        int32_t lhs, rhs, out = 0;
        size_t slot;
        bool slot_ok;
        switch (insn->opcode) {
        case TAC_INSN_CONST:
            out = insn->op1.kind == TAC_OPERAND_CONST_BOOL
                      ? insn->op1.as.bool_value : insn->op1.as.int_value;
            slot_ok = value_slot(program, &insn->result, &slot);
            if (slot_ok)
                values[slot] = out;
            break;
        case TAC_INSN_COPY:
            slot_ok = value_slot(program, &insn->op1, &slot);
            out = slot_ok ? values[slot]
                          : (insn->op1.kind == TAC_OPERAND_CONST_BOOL
                                 ? insn->op1.as.bool_value : insn->op1.as.int_value);
            slot_ok = value_slot(program, &insn->result, &slot);
            if (slot_ok)
                values[slot] = out;
            break;
        case TAC_INSN_BINARY:
            slot_ok = value_slot(program, &insn->op1, &slot);
            lhs = slot_ok ? values[slot]
                          : (insn->op1.kind == TAC_OPERAND_CONST_BOOL
                                 ? (int32_t)insn->op1.as.bool_value : insn->op1.as.int_value);
            slot_ok = value_slot(program, &insn->op2, &slot);
            rhs = slot_ok ? values[slot]
                          : (insn->op2.kind == TAC_OPERAND_CONST_BOOL
                                 ? (int32_t)insn->op2.as.bool_value : insn->op2.as.int_value);
            switch (insn->operator) {
            case TAC_OP_ADD: wide = (int64_t)lhs + rhs; goto check_range;
            case TAC_OP_SUB: wide = (int64_t)lhs - rhs; goto check_range;
            case TAC_OP_MUL: wide = (int64_t)lhs * rhs; goto check_range;
            case TAC_OP_DIV:
                if (rhs == 0) {
                    result.ok = false;
                    result.error_kind = "division-by-zero";
                    goto trap;
                }
                if (lhs == INT32_MIN && rhs == -1) {
                    result.ok = false;
                    result.error_kind = "integer-overflow";
                    goto trap;
                }
                out = lhs / rhs;
                break;
            check_range:
                if (wide < INT32_MIN || wide > INT32_MAX) {
                    result.ok = false;
                    result.error_kind = "integer-overflow";
                    goto trap;
                }
                out = (int32_t)wide;
                break;
            case TAC_OP_LT: out = lhs < rhs; break;
            case TAC_OP_GT: out = lhs > rhs; break;
            case TAC_OP_LE: out = lhs <= rhs; break;
            case TAC_OP_GE: out = lhs >= rhs; break;
            case TAC_OP_EQ: out = lhs == rhs; break;
            case TAC_OP_NE: out = lhs != rhs; break;
            }
            slot_ok = value_slot(program, &insn->result, &slot);
            if (slot_ok)
                values[slot] = out;
            break;
        trap:
            result.error_line = insn->span.line;
            result.error_column = insn->span.column;
            break;
        case TAC_INSN_UNARY:
            slot_ok = value_slot(program, &insn->op1, &slot);
            lhs = slot_ok ? values[slot]
                          : (insn->op1.kind == TAC_OPERAND_CONST_BOOL
                                 ? (int32_t)insn->op1.as.bool_value : insn->op1.as.int_value);
            if (insn->operator == TAC_UNOP_NEG) {
                if (lhs == INT32_MIN) {
                    result.ok = false;
                    result.error_kind = "integer-overflow";
                    result.error_line = insn->span.line;
                    result.error_column = insn->span.column;
                    break;
                }
                out = -lhs;
            } else {
                out = !lhs;
            }
            slot_ok = value_slot(program, &insn->result, &slot);
            if (slot_ok)
                values[slot] = out;
            break;
        case TAC_INSN_READ_BYTE: {
            int32_t byte =
                input_pos < ir_input_count ? ir_input_values[input_pos++] : -1;
            slot_ok = value_slot(program, &insn->result, &slot);
            if (slot_ok)
                values[slot] = byte;
            break;
        }
        case TAC_INSN_WRITE_BYTE: {
            slot_ok = value_slot(program, &insn->op1, &slot);
            out = slot_ok ? values[slot]
                          : (insn->op1.kind == TAC_OPERAND_CONST_BOOL
                                 ? insn->op1.as.bool_value : insn->op1.as.int_value);
            if (!ir_output_push(&outputs, &output_count, &output_capacity, out)) {
                result.ok = false;
                result.error_kind = "out-of-memory";
                break;
            }
            break;
        }
        case TAC_INSN_LOAD_MEM: {
            slot_ok = value_slot(program, &insn->op1, &slot);
            lhs = slot_ok ? values[slot] : insn->op1.as.int_value;
            if (lhs < 0 || lhs >= IR_MEM_WORDS) {
                result.ok = false;
                result.error_kind = "bad-address";
                result.error_line = insn->span.line;
                result.error_column = insn->span.column;
                break;
            }
            out = ir_memory[lhs];
            slot_ok = value_slot(program, &insn->result, &slot);
            if (slot_ok)
                values[slot] = out;
            break;
        }
        case TAC_INSN_STORE_MEM: {
            slot_ok = value_slot(program, &insn->op1, &slot);
            lhs = slot_ok ? values[slot] : insn->op1.as.int_value;
            slot_ok = value_slot(program, &insn->op2, &slot);
            rhs = slot_ok ? values[slot] : insn->op2.as.int_value;
            if (lhs < 0 || lhs >= IR_MEM_WORDS) {
                result.ok = false;
                result.error_kind = "bad-address";
                result.error_line = insn->span.line;
                result.error_column = insn->span.column;
                break;
            }
            ir_memory[lhs] = rhs;
            break;
        }
        case TAC_INSN_PRINT_INT: {
            slot_ok = value_slot(program, &insn->op1, &slot);
            out = slot_ok ? values[slot]
                          : (insn->op1.kind == TAC_OPERAND_CONST_BOOL
                                 ? insn->op1.as.bool_value : insn->op1.as.int_value);
            if (!ir_output_push(&outputs, &output_count, &output_capacity, out)) {
                result.ok = false;
                result.error_kind = "out-of-memory";
                break;
            }
            break;
        }
        case TAC_INSN_PRINT_BOOL: {
            slot_ok = value_slot(program, &insn->op1, &slot);
            out = slot_ok ? values[slot]
                          : (insn->op1.kind == TAC_OPERAND_CONST_BOOL
                                 ? insn->op1.as.bool_value : insn->op1.as.int_value);
            if (!ir_output_push(&outputs, &output_count, &output_capacity,
                                out != 0)) {
                result.ok = false;
                result.error_kind = "out-of-memory";
                break;
            }
            break;
        }
        case TAC_INSN_CJMP: {
            slot_ok = value_slot(program, &insn->op1, &slot);
            int32_t cond = slot_ok ? values[slot] : insn->op1.as.bool_value;
            uint32_t target = cond ? insn->op2.as.index : insn->op3.as.index;
            pc = label_target[target];
            continue;
        }
        case TAC_INSN_JMP:
            pc = label_target[insn->op1.as.index];
            continue;
        default:
            break;
        }
        if (!result.ok)
            break;
        pc++;
    }

    result.steps = steps;
    result.output_values = outputs;
    result.output_count = output_count;
    if (result.ok) {
        for (size_t i = 0; i < program->variable_count; i++)
            result.var_values[i] = values[i];
    }
    free(values);
    free(label_target);
    return result;
}

void ir_exec_result_free(IrExecResult *result) {
    free(result->var_values);
    result->var_values = NULL;
    free(result->output_values);
    result->output_values = NULL;
    result->output_count = 0;
}

bool ir_exec_equal(const IrExecResult *a, const IrExecResult *b,
                   const TacProgram *program) {
    if (a->ok != b->ok)
        return false;
    if (!a->ok) {
        if (strcmp(a->error_kind ? a->error_kind : "",
                   b->error_kind ? b->error_kind : "") != 0)
            return false;
        if (a->error_line != b->error_line || a->error_column != b->error_column)
            return false;
        return true;
    }
    if (a->output_count != b->output_count)
        return false;
    for (size_t i = 0; i < a->output_count; i++) {
        if (a->output_values[i] != b->output_values[i])
            return false;
    }
    for (size_t i = 0; i < program->variable_count; i++) {
        if (a->var_values[i] != b->var_values[i])
            return false;
    }
    return true;
}

int32_t ir_exec_var(const IrExecResult *result, const TacProgram *program,
                    uint32_t symbol_id, bool *found) {
    for (size_t i = 0; i < program->variable_count; i++) {
        if (program->variables[i].symbol_id == symbol_id) {
            *found = true;
            return result->var_values[i];
        }
    }
    *found = false;
    return 0;
}

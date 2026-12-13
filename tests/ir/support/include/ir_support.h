#ifndef IR_SUPPORT_H
#define IR_SUPPORT_H

/*
 * tests/ir 支撑层：轻量测试框架、AST 构造封装（基于真实 ast.h 构造器）、
 * TAC 手工构造器、TAC 参考解释器。仅用于单元测试，不属于编译器本身。
 *
 * 所有构造的 AST 都经过真实 semantic_analyze 标注后交给 tac_generate，
 * 与主流水线的 AST -> semantic -> TAC 路径一致。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "minic/ast.h"
#include "minic/common.h"
#include "minic/semantic.h"
#include "minic/symbol.h"
#include "minic/tac.h"
#include "minic/cfg.h"
#include "minic/optimize.h"

/* ---------------- 轻量测试框架 ---------------- */

extern int ir_checks_run;
extern int ir_checks_failed;

void ir_check_impl(bool cond, const char *expr, const char *file, int line);
void ir_check_str_impl(const char *expected, const char *actual,
                       const char *file, int line);
int ir_test_summary(void); /* 返回失败数 */

#define CHECK(cond) ir_check_impl((cond), #cond, __FILE__, __LINE__)
#define CHECK_STR_EQ(expected, actual) \
    ir_check_str_impl((expected), (actual), __FILE__, __LINE__)

/* ---------------- 编译会话与诊断 ---------------- */

/* 测试共用的编译内存区（惰性创建）。 */
Compilation *ir_compilation(void);
void ir_diag_init(DiagnosticList *list);
SourceSpan ir_span(void); /* 默认测试位置 */
SourceSpan ir_span_at(uint32_t line, uint32_t column, uint32_t length);

/* ---------------- AST 构造封装 ---------------- */

AstNode *ir_int(int32_t value);
AstNode *ir_bool(bool value);
AstNode *ir_var(const char *name, MinicType type);
AstNode *ir_unary(AstUnaryOp op, AstNode *operand);
AstNode *ir_binary(AstBinaryOp op, AstNode *lhs, AstNode *rhs);
AstNode *ir_decl(const char *name, MinicType type,
                 AstNode *init); /* init 可为 NULL（默认初始化） */
AstNode *ir_assign(const char *name, AstNode *value);
AstNode *ir_if(AstNode *cond, AstNode *then_stmt, AstNode *else_stmt);
AstNode *ir_while(AstNode *cond, AstNode *body);
AstNode *ir_read_byte(void);
AstNode *ir_load(AstNode *address);
AstNode *ir_write_byte(AstNode *value);
AstNode *ir_store(AstNode *address, AstNode *value);
AstNode *ir_print_int(AstNode *value);
AstNode *ir_print_bool(AstNode *value);
AstNode *ir_block(AstNode **items, size_t count);
AstNode *ir_block2(AstNode *first, ...); /* 以 NULL 结尾的便捷形式 */
AstProgram *ir_program(AstNode *main_block);
void ir_set_span(AstNode *node, uint32_t line, uint32_t column, uint32_t length);

/* 运行真实语义分析；失败时记录测试失败并返回 NULL。 */
SemanticInfo *ir_semantic(AstProgram *program);

/* ---------------- TAC 手工构造器 ---------------- */

typedef struct {
    TacProgram prog;
} IrTacBuilder;

void ir_tac_init(IrTacBuilder *builder);
void ir_tac_destroy(IrTacBuilder *builder);
TacOperand ir_tac_temp(IrTacBuilder *builder, MinicType type);
TacOperand ir_tac_label(IrTacBuilder *builder);
TacOperand ir_tac_var(IrTacBuilder *builder, MinicType type); /* 自动分配 symbol_id */
void ir_tac_emit(IrTacBuilder *builder, TacOpcode opcode, uint8_t operator,
                 TacOperand op1, TacOperand op2, TacOperand op3,
                 TacOperand result, SourceSpan span);
void ir_emit_const(IrTacBuilder *b, TacOperand result, TacOperand value);
void ir_emit_copy(IrTacBuilder *b, TacOperand result, TacOperand src);
void ir_emit_bin(IrTacBuilder *b, TacOperand result, TacBinaryOp op,
                 TacOperand lhs, TacOperand rhs);
void ir_emit_unary(IrTacBuilder *b, TacOperand result, TacUnaryOp op,
                   TacOperand operand);
void ir_emit_cjmp(IrTacBuilder *b, TacOperand cond, TacOperand if_true,
                  TacOperand if_false);
void ir_emit_jmp(IrTacBuilder *b, TacOperand label);
void ir_emit_label(IrTacBuilder *b, TacOperand label);

/* ---------------- TAC 工具 ---------------- */

/* 完整文本形式（每行一条指令，\n 分隔），调用方 free。 */
char *ir_tac_text(const TacProgram *program);
bool ir_tac_contains(const TacProgram *program, const char *substring);

/* 运行优化并检查输出合法；返回是否全部通过。 */
bool ir_optimize_and_check(const TacProgram *input, TacProgram **out_optimized,
                           OptimizationReport **out_report);

/* ---------------- TAC 参考解释器 ---------------- */

typedef struct {
    bool ok;                    /* true = 正常终止，false = 运行时错误 */
    const char *error_kind;     /* "division-by-zero" / "integer-overflow" /
                                   "bad-address"，静态串 */
    uint32_t error_line;
    uint32_t error_column;
    int64_t steps;
    int32_t *var_values;        /* 按 variables[] 顺序，variable_count 项 */
    int32_t *output_values;     /* WriteByte/PrintInt 的值、PrintBool 的 0/1，
                                   按发生顺序；output_count 项 */
    size_t output_count;
} IrExecResult;

/* 设置 read_byte 的脚本化输入（按字节取值）；NULL/0 表示立即 EOF。
 * 指向的数组在执行期间必须保持有效。 */
void ir_set_input(const int32_t *values, size_t count);

/* 执行 TAC；变量与内存初值 0，最多 max_steps 条指令。 */
IrExecResult ir_execute(const TacProgram *program, int64_t max_steps);
void ir_exec_result_free(IrExecResult *result);

/* 等价性比较：执行状态、错误类别与位置、输出序列、源变量最终值。 */
bool ir_exec_equal(const IrExecResult *a, const IrExecResult *b,
                   const TacProgram *program);

/* 取源变量的最终值（按 symbol_id），未找到返回 0 并置 *found=false。 */
int32_t ir_exec_var(const IrExecResult *result, const TacProgram *program,
                    uint32_t symbol_id, bool *found);

#endif /* IR_SUPPORT_H */

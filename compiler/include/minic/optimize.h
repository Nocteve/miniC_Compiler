#ifndef MINIC_OPTIMIZE_H
#define MINIC_OPTIMIZE_H

/*
 * TAC 优化（docs/TAC与优化规格说明书.md 第 7~12 章）。
 *
 * 默认流程（重复至不动点）：
 *   构建 CFG -> 常量传播 -> 常量折叠 -> 条件分支化简
 *   -> 不可达代码消除 -> 活跃变量分析与死亡临时变量消除 -> 重建 CFG
 *
 * 优化保持以下可观察行为：正常终止或运行时错误、错误种类和位置、
 * 源变量最终值、整数溢出和除零是否实际发生、短路求值顺序。
 * 输入 TacProgram 不被修改；输出全新的 TacProgram 与统计报告。
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "minic/tac.h"

typedef struct {
    size_t instructions_before;
    size_t instructions_after;
    size_t blocks_before;
    size_t blocks_after;
    size_t constant_folds;                        /* 常量折叠次数 */
    size_t constant_propagations;                 /* 常量传播替换次数 */
    size_t branches_simplified;                   /* 化简的条件分支数 */
    size_t unreachable_blocks_removed;            /* 删除的不可达块数 */
    size_t dead_temporary_instructions_removed;   /* 删除的死亡临时变量指令数 */
    size_t rounds;                                /* 优化轮数 */
} OptimizationReport;

/*
 * 优化入口。成功时 *out_optimized 为独立的新 TacProgram，
 * *out_report 为统计信息；两者由调用方用 tac_program_destroy / free 释放。
 */
bool tac_optimize(const TacProgram *input,
                  TacProgram **out_optimized,
                  OptimizationReport **out_report,
                  DiagnosticList *diagnostics);

void optimization_report_print_json(const OptimizationReport *report, FILE *out);

#endif /* MINIC_OPTIMIZE_H */

/*
 * MiniC 诊断信息：阶段、位置、消息，动态数组收集。
 *
 * 依据《系统架构与模块接口设计》3.2 节：
 * - 诊断列表使用动态数组；
 * - 词法和语法阶段遇不可恢复错误时停止当前阶段；
 * - 语义阶段可以收集多个独立错误；
 * - 存在错误时流水线不进入依赖该阶段结果的后续阶段。
 */
#ifndef MINIC_DIAGNOSTIC_H
#define MINIC_DIAGNOSTIC_H

#include <stdbool.h>
#include <stddef.h>

#include "minic/common.h"
#include "minic/json.h"

typedef enum {
    DIAG_LEXER = 0,
    DIAG_PARSER,
    DIAG_SEMANTIC,
    DIAG_IR,
    DIAG_TARGET,
    DIAG_RUNTIME,
    DIAG_IO,
    DIAG_INTERNAL
} DiagnosticStage;

typedef struct {
    DiagnosticStage stage;
    SourceSpan span;
    char *message; /* 编译内存区拥有 */
} Diagnostic;

typedef struct {
    Compilation *compilation; /* 列表缓冲区的内存区来源 */
    Diagnostic *data;
    size_t length;
    size_t capacity;
} DiagnosticList;

/*
 * 初始化列表并绑定编译内存区。compilation 为后续 diag_report 的
 * 格式化消息与列表扩容提供分配来源；为 NULL 时 diag_report 失败。
 */
void diag_list_init(DiagnosticList *list, Compilation *compilation);

/* 记录一条诊断，消息按 printf 风格格式化到编译内存区。失败返回 false。 */
bool diag_report(DiagnosticList *list,
                 DiagnosticStage stage,
                 SourceSpan span,
                 const char *format,
                 ...);

/* 列表中的诊断数量。 */
size_t diag_count(const DiagnosticList *list);

/* 阶段名："lexer"、"parser"、"semantic" 等，用于文本与 JSON 输出。 */
const char *diag_stage_name(DiagnosticStage stage);

/*
 * 写出《系统架构与模块接口设计》5.5 节的错误 JSON：
 *   {"status": "failed" | "ok", "errors": [{"stage","message","span"}, ...]}
 * span 包含 file（非 NULL 时）、line、column、offset、length。
 */
bool diag_write_json(const DiagnosticList *list, JsonBuffer *buffer);

#endif /* MINIC_DIAGNOSTIC_H */

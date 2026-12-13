/*
 * MiniC 语义分析接口。
 *
 * 依据《系统架构与模块接口设计》4.3 节：
 *   bool semantic_analyze(AstProgram *program, SemanticInfo **out_semantic,
 *                         DiagnosticList *diagnostics);
 *
 * SemanticInfo 包含符号表、作用域树、每个声明的唯一 symbol_id、
 * 每个变量引用绑定的 symbol_id 和每个表达式节点的推导类型。
 * 语义分析把表达式类型、符号绑定和作用域写入 SemanticInfo 的
 * 按节点 id 索引数组，原始 AST 结构保持不变。
 *
 * 依据《MiniC 语言规格说明书》第 6 章实现的检查：
 * - int / bool 严格类型，无隐式转换；
 * - 变量在完整声明结束后可见，初始化表达式绑定外层同名变量；
 * - 同一作用域重复声明报错；内层作用域允许遮蔽外层；
 * - if / while 条件必须是 bool；
 * - 语义阶段收集多个独立错误，错误级联被抑制。
 *
 * 返回值：诊断列表中没有错误时返回 true；只要存在诊断（语义错误）
 * 即返回 false，调用方不得把程序交给 TAC 生成器。
 */
#ifndef MINIC_SEMANTIC_H
#define MINIC_SEMANTIC_H

#include <stdbool.h>
#include <stddef.h>

#include "minic/common.h"
#include "minic/diagnostic.h"
#include "minic/symbol.h"
#include "minic/ast.h"

typedef struct SemanticInfo SemanticInfo;

struct SemanticInfo {
    Compilation *compilation; /* 拥有本对象及其中数组 */
    SymbolTable *symbols;
    ScopeId root_scope; /* main 最外层语句块作用域（恒为 1） */
    /* 按节点 id 索引的标注数组，长度为 node_count（node id 从 1 开始） */
    size_t node_count;
    MinicType *node_types;
    SymbolId *node_symbols;
    ScopeId *node_scopes;
};

bool semantic_analyze(AstProgram *program,
                      SemanticInfo **out_semantic,
                      DiagnosticList *diagnostics);

/* 与 semantic_analyze 相同，但当存在语义错误（非 OOM）时也会通过
 * out_symbols 返回已收集的符号表，便于输出 symbols.json 与错误明细。 */
bool semantic_analyze_with_symbols(AstProgram *program,
                                   SemanticInfo **out_semantic,
                                   SymbolTable **out_symbols,
                                   DiagnosticList *diagnostics);

#endif /* MINIC_SEMANTIC_H */

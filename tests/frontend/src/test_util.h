#ifndef FRONTEND_TEST_UTIL_H
#define FRONTEND_TEST_UTIL_H

/* 测试辅助：在内存源码字符串上运行词法和语法分析。
 * 直接链接正式的公共基础设施（common.c / diagnostic.c），
 * 与真实编译流程保持一致：Compilation 拥有源码副本与诊断消息。 */

#include <stdbool.h>

#include "minic/ast.h"
#include "minic/common.h"
#include "minic/diagnostic.h"
#include "minic/token.h"

typedef struct {
    Compilation *compilation;
    TokenStream tokens;
    DiagnosticList diags;
    bool lex_ok;
} LexResult;

typedef struct {
    LexResult lex;
    AstProgram *program;
    bool parse_ok;
} ParseResult;

/* 词法分析一段内存中的源码（file_name 固定为 "test.mc"）。
 * Compilation 复制源码，结果对象在对应 free 前始终有效。 */
LexResult lex_string(const char *src);
void lex_result_free(LexResult *result);

/* 先词法后语法；parse_ok 要求两个阶段都成功且 program 非空。 */
ParseResult parse_string(const char *src);
void parse_result_free(ParseResult *result);

/* 统计某阶段的诊断数量（测试断言用）。 */
size_t test_diag_count(const DiagnosticList *diags, DiagnosticStage stage);

/* 便捷查找：块的第 index 个 blockItem 的 AstNode*。 */
AstNode *block_item(AstBlock *block, size_t index);

#endif /* FRONTEND_TEST_UTIL_H */

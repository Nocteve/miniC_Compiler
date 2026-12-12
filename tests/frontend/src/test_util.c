#include "test_util.h"

LexResult lex_string(const char *src) {
    LexResult result;
    const SourceFile *source;
    result.compilation = compilation_create("test.mc", src);
    result.lex_ok = false;
    token_stream_init(&result.tokens);
    diag_list_init(&result.diags, result.compilation);
    if (!result.compilation) {
        return result;
    }
    source = compilation_source(result.compilation);
    if (!source) {
        return result;
    }
    result.lex_ok = lexer_scan(source, &result.tokens, &result.diags);
    return result;
}

void lex_result_free(LexResult *result) {
    token_stream_free(&result->tokens);
    compilation_destroy(result->compilation);
    result->compilation = NULL;
}

ParseResult parse_string(const char *src) {
    ParseResult result;
    result.lex = lex_string(src);
    result.program = NULL;
    result.parse_ok = false;
    if (result.lex.lex_ok) {
        result.parse_ok = parser_parse(&result.lex.tokens, &result.program,
                                       &result.lex.diags);
    }
    return result;
}

void parse_result_free(ParseResult *result) {
    if (result->program) {
        ast_free_program(result->program);
        result->program = NULL;
    }
    lex_result_free(&result->lex);
}

size_t test_diag_count(const DiagnosticList *diags, DiagnosticStage stage) {
    size_t i, n = 0;
    if (!diags) return 0;
    for (i = 0; i < diags->length; i++) {
        if (diags->data[i].stage == stage) n++;
    }
    return n;
}

AstNode *block_item(AstBlock *block, size_t index) {
    if (!block || index >= block->count) return NULL;
    return block->items[index];
}

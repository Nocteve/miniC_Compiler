#include "minic/output.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <direct.h>
#define MINIC_MKDIR(path) _mkdir(path)
#else
#include <sys/stat.h>
#define MINIC_MKDIR(path) mkdir(path, 0777)
#endif

static bool set_error(char *error, size_t size, const char *message, const char *path) {
    if (error && size) snprintf(error, size, message, path);
    return false;
}

bool output_make_directories(const char *path, char *error, size_t error_size) {
    if (!path || !*path) return set_error(error, error_size, "输出目录为空%s", "");
    size_t path_size = strlen(path) + 1;
    char *copy = (char *)malloc(path_size);
    if (!copy) return set_error(error, error_size, "无法分配路径内存%s", "");
    memcpy(copy, path, path_size);

    for (char *p = copy + 1; *p; ++p) {
        if (*p != '/' && *p != '\\') continue;
        char saved = *p;
        *p = '\0';
        if (copy[0] && !(strlen(copy) == 2 && copy[1] == ':') && MINIC_MKDIR(copy) != 0 && errno != EEXIST) {
            snprintf(error, error_size, "无法创建目录 %s", copy);
            free(copy);
            return false;
        }
        *p = saved;
    }

    bool ok = MINIC_MKDIR(copy) == 0 || errno == EEXIST;
    if (!ok) snprintf(error, error_size, "无法创建目录 %s", copy);
    free(copy);
    return ok;
}

bool output_write_text(const char *path,
                       const char *data,
                       size_t length,
                       char *error,
                       size_t error_size) {
    FILE *file = fopen(path, "wb");
    if (!file) return set_error(error, error_size, "无法写入 %s", path);
    bool ok = fwrite(data, 1, length, file) == length;
    if (fclose(file) != 0) ok = false;
    if (!ok) return set_error(error, error_size, "写入文件失败 %s", path);
    return true;
}

static bool write_buffer(const char *path,
                         JsonBuffer *buffer,
                         char *error,
                         size_t error_size) {
    return output_write_text(path, json_buffer_data(buffer), json_buffer_length(buffer), error, error_size);
}

bool output_write_tokens(const TokenStream *tokens,
                         const char *source_name,
                         const char *path,
                         Compilation *compilation,
                         char *error,
                         size_t error_size) {
    JsonBuffer json;
    json_buffer_init(&json, compilation);
    bool ok = json_begin_object(&json) && json_key(&json, "source") && json_string_value(&json, source_name) &&
              json_key(&json, "tokens") && json_begin_array(&json);
    for (size_t i = 0; ok && i < tokens->count; ++i) {
        const Token *token = &tokens->tokens[i];
        ok = json_begin_object(&json) && json_key(&json, "id") && json_uint_value(&json, token->id) &&
             json_key(&json, "kind") && json_string_value(&json, token_kind_name(token->kind)) &&
             json_key(&json, "lexeme") && json_string_value(&json, token->lexeme) &&
             json_key(&json, "value");
        if (ok) {
            ok = token->has_literal ? json_int_value(&json, token->int_value) : json_null_value(&json);
        }
        ok = ok && json_key(&json, "span") && json_span_value(&json, &token->span) && json_end_object(&json);
    }
    ok = ok && json_end_array(&json) && json_end_object(&json);
    if (!ok) return set_error(error, error_size, "生成 Token JSON 失败%s", "");
    return write_buffer(path, &json, error, error_size);
}

static bool ast_write_node(JsonBuffer *json, const AstNode *node, const SemanticInfo *semantic) {
    if (!node) return json_null_value(json);
    bool ok = json_begin_object(json) && json_key(json, "kind") &&
              json_string_value(json, ast_kind_name(node->kind)) && json_key(json, "id") &&
              json_uint_value(json, node->id) && json_key(json, "span") &&
              json_span_value(json, &node->span);

    if (ok && semantic && node->id < semantic->node_count) {
        MinicType type = semantic->node_types[node->id];
        SymbolId symbol = semantic->node_symbols[node->id];
        ScopeId scope = semantic->node_scopes[node->id];
        if (type != MINIC_TYPE_INVALID) {
            ok = json_key(json, "type") && json_string_value(json, minic_type_name(type));
        }
        if (ok && symbol != 0) {
            ok = json_key(json, "symbol_id") && json_uint_value(json, symbol);
        }
        if (ok && scope != 0) {
            ok = json_key(json, "scope_id") && json_uint_value(json, scope);
        }
    }

    switch (node->kind) {
        case AST_PROGRAM:
            ok = ok && json_key(json, "body") &&
                 ast_write_node(json, (const AstNode *)((const AstProgram *)node)->body, semantic);
            break;
        case AST_BLOCK: {
            const AstBlock *block = (const AstBlock *)node;
            ok = ok && json_key(json, "items") && json_begin_array(json);
            for (size_t i = 0; ok && i < block->count; ++i) {
                ok = ast_write_node(json, block->items[i], semantic);
            }
            ok = ok && json_end_array(json);
            break;
        }
        case AST_DECLARATION: {
            const AstDeclaration *decl = (const AstDeclaration *)node;
            ok = ok && json_key(json, "data_type") && json_string_value(json, ast_type_name(decl->type)) &&
                 json_key(json, "name") && json_string_value(json, decl->name) &&
                 json_key(json, "name_span") && json_span_value(json, &decl->name_span) &&
                 json_key(json, "init") && ast_write_node(json, decl->init, semantic);
            break;
        }
        case AST_IF: {
            const AstIf *value = (const AstIf *)node;
            ok = ok && json_key(json, "condition") && ast_write_node(json, value->cond, semantic) &&
                 json_key(json, "then") && ast_write_node(json, value->then_branch, semantic) &&
                 json_key(json, "else") && ast_write_node(json, value->else_branch, semantic);
            break;
        }
        case AST_WHILE: {
            const AstWhile *value = (const AstWhile *)node;
            ok = ok && json_key(json, "condition") && ast_write_node(json, value->cond, semantic) &&
                 json_key(json, "body") && ast_write_node(json, (const AstNode *)value->body, semantic);
            break;
        }
        case AST_ASSIGN: {
            const AstAssign *value = (const AstAssign *)node;
            ok = ok && json_key(json, "name") && json_string_value(json, value->name) &&
                 json_key(json, "name_span") && json_span_value(json, &value->name_span) &&
                 json_key(json, "value") && ast_write_node(json, value->value, semantic);
            break;
        }
        case AST_EMPTY:
            break;
        case AST_INT_LITERAL:
            ok = ok && json_key(json, "value") && json_int_value(json, ((const AstIntLiteral *)node)->value);
            break;
        case AST_BOOL_LITERAL:
            ok = ok && json_key(json, "value") && json_bool_value(json, ((const AstBoolLiteral *)node)->value);
            break;
        case AST_IDENTIFIER: {
            const AstIdentifier *value = (const AstIdentifier *)node;
            ok = ok && json_key(json, "name") && json_string_value(json, value->name) &&
                 json_key(json, "name_span") && json_span_value(json, &value->name_span);
            break;
        }
        case AST_UNARY: {
            const AstUnary *value = (const AstUnary *)node;
            ok = ok && json_key(json, "operator") && json_string_value(json, ast_unary_op_symbol(value->op)) &&
                 json_key(json, "operand") && ast_write_node(json, value->operand, semantic);
            break;
        }
        case AST_BINARY: {
            const AstBinary *value = (const AstBinary *)node;
            ok = ok && json_key(json, "operator") && json_string_value(json, ast_binary_op_symbol(value->op)) &&
                 json_key(json, "lhs") && ast_write_node(json, value->lhs, semantic) &&
                 json_key(json, "rhs") && ast_write_node(json, value->rhs, semantic);
            break;
        }
        case AST_READ_BYTE:
            break;
        case AST_LOAD: {
            const AstLoad *value = (const AstLoad *)node;
            ok = ok && json_key(json, "address") && ast_write_node(json, value->address, semantic);
            break;
        }
        case AST_WRITE_BYTE: {
            const AstWriteByte *value = (const AstWriteByte *)node;
            ok = ok && json_key(json, "value") && ast_write_node(json, value->value, semantic);
            break;
        }
        case AST_STORE: {
            const AstStore *value = (const AstStore *)node;
            ok = ok && json_key(json, "address") && ast_write_node(json, value->address, semantic) &&
                 json_key(json, "value") && ast_write_node(json, value->value, semantic);
            break;
        }
        case AST_PRINT_INT: {
            const AstPrintInt *value = (const AstPrintInt *)node;
            ok = ok && json_key(json, "value") && ast_write_node(json, value->value, semantic);
            break;
        }
        case AST_PRINT_BOOL: {
            const AstPrintBool *value = (const AstPrintBool *)node;
            ok = ok && json_key(json, "value") && ast_write_node(json, value->value, semantic);
            break;
        }
        default:
            return false;
    }
    return ok && json_end_object(json);
}

bool output_write_ast(const AstProgram *program,
                      const SemanticInfo *semantic,
                      const char *path,
                      Compilation *compilation,
                      char *error,
                      size_t error_size) {
    JsonBuffer json;
    json_buffer_init(&json, compilation);
    if (!ast_write_node(&json, (const AstNode *)program, semantic)) {
        return set_error(error, error_size, "生成 AST JSON 失败%s", "");
    }
    return write_buffer(path, &json, error, error_size);
}

bool output_write_symbols(const SymbolTable *symbols,
                          const char *path,
                          Compilation *compilation,
                          char *error,
                          size_t error_size) {
    JsonBuffer json;
    json_buffer_init(&json, compilation);
    if (!symbol_table_write_json(symbols, &json)) {
        return set_error(error, error_size, "生成符号表 JSON 失败%s", "");
    }
    return write_buffer(path, &json, error, error_size);
}

bool output_write_errors(const DiagnosticList *diagnostics,
                         const char *path,
                         Compilation *compilation,
                         char *error,
                         size_t error_size) {
    JsonBuffer json;
    json_buffer_init(&json, compilation);
    if (!diag_write_json(diagnostics, &json)) {
        return set_error(error, error_size, "生成错误 JSON 失败%s", "");
    }
    return write_buffer(path, &json, error, error_size);
}

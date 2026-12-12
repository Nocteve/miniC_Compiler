#include "minic/symbol.h"

#include <string.h>

struct SymbolTable {
    Compilation *compilation;
    Symbol *symbols;
    size_t symbol_count;
    size_t symbol_capacity;
    Scope *scopes;
    size_t scope_count;
    size_t scope_capacity;
};

const char *minic_type_name(MinicType type)
{
    switch (type) {
    case MINIC_TYPE_INT:
        return "int";
    case MINIC_TYPE_BOOL:
        return "bool";
    default:
        return "invalid";
    }
}

SymbolTable *symbol_table_create(Compilation *compilation)
{
    SymbolTable *table;

    if (compilation == NULL) {
        return NULL;
    }
    table = (SymbolTable *)compilation_alloc(compilation, sizeof(SymbolTable));
    if (table == NULL) {
        return NULL;
    }
    table->compilation = compilation;
    return table;
}

static bool grow_array(void **data, size_t *capacity, size_t element_size,
                       Compilation *compilation)
{
    size_t new_capacity;
    void *new_data;

    new_capacity = *capacity ? *capacity * 2 : 16;
    new_data = compilation_alloc_array(compilation, new_capacity, element_size);
    if (new_data == NULL) {
        return false;
    }
    if (*data != NULL) {
        memcpy(new_data, *data, *capacity * element_size);
    }
    *data = new_data;
    *capacity = new_capacity;
    return true;
}

ScopeId symbol_add_scope(SymbolTable *table, Compilation *compilation, ScopeId parent)
{
    Scope scope;

    if (table == NULL) {
        return 0;
    }
    if (table->scope_count == table->scope_capacity) {
        if (!grow_array((void **)&table->scopes, &table->scope_capacity,
                        sizeof(Scope), compilation)) {
            return 0;
        }
    }
    memset(&scope, 0, sizeof(scope));
    scope.id = (ScopeId)(table->scope_count + 1); /* id 与数组下标一一对应 */
    scope.parent = parent;
    table->scopes[table->scope_count++] = scope;
    return scope.id;
}

static const Scope *find_scope(const SymbolTable *table, ScopeId id)
{
    if (table == NULL || id == 0 || id > table->scope_count) {
        return NULL;
    }
    return &table->scopes[id - 1];
}

SymbolDeclareResult symbol_declare(SymbolTable *table,
                                   Compilation *compilation,
                                   ScopeId scope_id,
                                   const char *name,
                                   MinicType type,
                                   SourceSpan declaration_span,
                                   bool main_outer,
                                   SymbolId *out_id)
{
    Scope *scope;
    Symbol symbol;
    size_t i;

    if (out_id != NULL) {
        *out_id = 0;
    }
    if (table == NULL || name == NULL) {
        return SYMBOL_DECLARE_DUPLICATE;
    }
    scope = (Scope *)find_scope(table, scope_id);
    if (scope == NULL) {
        return SYMBOL_DECLARE_DUPLICATE;
    }
    /* 同作用域重复声明检查 */
    for (i = 0; i < scope->local_count; ++i) {
        const Symbol *existing = &table->symbols[scope->locals[i] - 1];
        if (strcmp(existing->name, name) == 0) {
            return SYMBOL_DECLARE_DUPLICATE;
        }
    }
    if (table->symbol_count == table->symbol_capacity) {
        if (!grow_array((void **)&table->symbols, &table->symbol_capacity,
                        sizeof(Symbol), compilation)) {
            return SYMBOL_DECLARE_DUPLICATE;
        }
    }
    memset(&symbol, 0, sizeof(symbol));
    symbol.id = (SymbolId)(table->symbol_count + 1);
    symbol.ir_name = compilation_sprintf(compilation, "v%u", symbol.id);
    if (symbol.ir_name == NULL) {
        return SYMBOL_DECLARE_DUPLICATE;
    }
    symbol.name = name;
    symbol.type = type;
    symbol.scope_id = scope_id;
    symbol.main_outer = main_outer;
    symbol.declaration_span = declaration_span;
    table->symbols[table->symbol_count++] = symbol;

    if (scope->local_count == scope->local_capacity) {
        SymbolId *new_locals;
        size_t new_capacity = scope->local_capacity ? scope->local_capacity * 2 : 8;

        new_locals = (SymbolId *)compilation_alloc_array(compilation, new_capacity,
                                                         sizeof(SymbolId));
        if (new_locals == NULL) {
            return SYMBOL_DECLARE_DUPLICATE; /* 符号已写入但locals失败，视为内部错误 */
        }
        if (scope->locals != NULL) {
            memcpy(new_locals, scope->locals, scope->local_count * sizeof(SymbolId));
        }
        scope->locals = new_locals;
        scope->local_capacity = new_capacity;
    }
    scope->locals[scope->local_count++] = symbol.id;
    if (out_id != NULL) {
        *out_id = symbol.id;
    }
    return SYMBOL_DECLARE_OK;
}

SymbolId symbol_lookup(const SymbolTable *table, ScopeId from_scope, const char *name)
{
    ScopeId scope_id = from_scope;

    if (table == NULL || name == NULL) {
        return 0;
    }
    while (scope_id != 0) {
        const Scope *scope = find_scope(table, scope_id);
        size_t i;

        if (scope == NULL) {
            return 0;
        }
        for (i = 0; i < scope->local_count; ++i) {
            const Symbol *symbol = &table->symbols[scope->locals[i] - 1];
            if (strcmp(symbol->name, name) == 0) {
                return symbol->id;
            }
        }
        scope_id = scope->parent;
    }
    return 0;
}

const Symbol *symbol_get(const SymbolTable *table, SymbolId id)
{
    if (table == NULL || id == 0 || id > table->symbol_count) {
        return NULL;
    }
    return &table->symbols[id - 1];
}

const Scope *scope_get(const SymbolTable *table, ScopeId id)
{
    return find_scope(table, id);
}

size_t symbol_count(const SymbolTable *table)
{
    return table != NULL ? table->symbol_count : 0;
}

size_t scope_count(const SymbolTable *table)
{
    return table != NULL ? table->scope_count : 0;
}

bool symbol_table_write_json(const SymbolTable *table, JsonBuffer *buffer)
{
    size_t i;

    if (table == NULL || buffer == NULL) {
        return false;
    }
    if (!json_begin_object(buffer)) {
        return false;
    }
    if (!json_key(buffer, "symbols") || !json_begin_array(buffer)) {
        return false;
    }
    for (i = 0; i < table->symbol_count; ++i) {
        const Symbol *symbol = &table->symbols[i];
        if (!json_begin_object(buffer) ||
            !json_key(buffer, "symbol_id") ||
            !json_uint_value(buffer, symbol->id) ||
            !json_key(buffer, "ir_name") ||
            !json_string_value(buffer, symbol->ir_name) ||
            !json_key(buffer, "name") ||
            !json_string_value(buffer, symbol->name) ||
            !json_key(buffer, "type") ||
            !json_string_value(buffer, minic_type_name(symbol->type)) ||
            !json_key(buffer, "scope_id") ||
            !json_uint_value(buffer, symbol->scope_id) ||
            !json_key(buffer, "main_outer") ||
            !json_bool_value(buffer, symbol->main_outer) ||
            !json_key(buffer, "declaration_span") ||
            !json_span_value(buffer, &symbol->declaration_span) ||
            !json_end_object(buffer)) {
            return false;
        }
    }
    if (!json_end_array(buffer)) {
        return false;
    }
    if (!json_key(buffer, "scopes") || !json_begin_array(buffer)) {
        return false;
    }
    for (i = 0; i < table->scope_count; ++i) {
        const Scope *scope = &table->scopes[i];
        if (!json_begin_object(buffer) ||
            !json_key(buffer, "scope_id") ||
            !json_uint_value(buffer, scope->id)) {
            return false;
        }
        if (!json_key(buffer, "parent")) {
            return false;
        }
        if (scope->parent == 0) {
            if (!json_null_value(buffer)) {
                return false;
            }
        } else if (!json_uint_value(buffer, scope->parent)) {
            return false;
        }
        if (!json_end_object(buffer)) {
            return false;
        }
    }
    return json_end_array(buffer) && json_end_object(buffer);
}

#include "minic/diagnostic.h"

#include "minic/json.h"

#include <stdarg.h>
#include <string.h>

void diag_list_init(DiagnosticList *list, Compilation *compilation)
{
    if (list != NULL) {
        list->compilation = compilation;
        list->data = NULL;
        list->length = 0;
        list->capacity = 0;
    }
}

size_t diag_count(const DiagnosticList *list)
{
    return list != NULL ? list->length : 0;
}

const char *diag_stage_name(DiagnosticStage stage)
{
    static const char *const names[] = {
        [DIAG_LEXER] = "lexer",
        [DIAG_PARSER] = "parser",
        [DIAG_SEMANTIC] = "semantic",
        [DIAG_IR] = "ir",
        [DIAG_TARGET] = "target",
        [DIAG_RUNTIME] = "runtime",
        [DIAG_IO] = "io",
        [DIAG_INTERNAL] = "internal"
    };
    if ((size_t)stage < sizeof(names) / sizeof(names[0]) && names[stage] != NULL) {
        return names[stage];
    }
    return "internal";
}

bool diag_report(DiagnosticList *list,
                 DiagnosticStage stage,
                 SourceSpan span,
                 const char *format,
                 ...)
{
    Diagnostic diagnostic;
    va_list args;

    if (list == NULL || list->compilation == NULL || format == NULL) {
        return false;
    }
    if (list->length == list->capacity) {
        size_t new_capacity = list->capacity ? list->capacity * 2 : 8;
        Diagnostic *new_data =
            (Diagnostic *)compilation_alloc_array(list->compilation, new_capacity,
                                                  sizeof(Diagnostic));
        if (new_data == NULL) {
            return false;
        }
        if (list->data != NULL) {
            memcpy(new_data, list->data, list->length * sizeof(Diagnostic));
        }
        list->data = new_data;
        list->capacity = new_capacity;
    }
    diagnostic.stage = stage;
    diagnostic.span = span;
    va_start(args, format);
    diagnostic.message = compilation_vsprintf(list->compilation, format, args);
    va_end(args);
    if (diagnostic.message == NULL) {
        return false;
    }
    list->data[list->length++] = diagnostic;
    return true;
}

bool diag_write_json(const DiagnosticList *list, JsonBuffer *buffer)
{
    size_t i;

    if (buffer == NULL) {
        return false;
    }
    if (!json_begin_object(buffer)) {
        return false;
    }
    if (!json_key(buffer, "status") ||
        !json_string_value(buffer, diag_count(list) > 0 ? "failed" : "ok")) {
        return false;
    }
    if (!json_key(buffer, "errors") || !json_begin_array(buffer)) {
        return false;
    }
    for (i = 0; list != NULL && i < list->length; ++i) {
        const Diagnostic *diagnostic = &list->data[i];
        if (!json_begin_object(buffer) ||
            !json_key(buffer, "stage") ||
            !json_string_value(buffer, diag_stage_name(diagnostic->stage)) ||
            !json_key(buffer, "message") ||
            !json_string_value(buffer, diagnostic->message) ||
            !json_key(buffer, "span") ||
            !json_span_value(buffer, &diagnostic->span) ||
            !json_end_object(buffer)) {
            return false;
        }
    }
    return json_end_array(buffer) && json_end_object(buffer);
}

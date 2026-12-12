#include "minic/json.h"

#include <stdio.h>
#include <string.h>

void json_buffer_init(JsonBuffer *buffer, Compilation *compilation)
{
    if (buffer == NULL) {
        return;
    }
    buffer->compilation = compilation;
    buffer->data = NULL;
    buffer->length = 0;
    buffer->capacity = 0;
    buffer->container_stack = NULL;
    buffer->first_stack = NULL;
    buffer->depth = 0;
    buffer->stack_capacity = 0;
    buffer->after_key = 0;
}

const char *json_buffer_data(const JsonBuffer *buffer)
{
    return buffer != NULL ? buffer->data : NULL;
}

size_t json_buffer_length(const JsonBuffer *buffer)
{
    return buffer != NULL ? buffer->length : 0;
}

static bool reserve(JsonBuffer *buffer, size_t extra)
{
    size_t needed;
    size_t new_capacity;
    char *new_data;

    if (buffer == NULL || buffer->compilation == NULL) {
        return false;
    }
    needed = buffer->length + extra + 1; /* +1 留给结尾 NUL */
    if (needed <= buffer->capacity) {
        return true;
    }
    new_capacity = buffer->capacity ? buffer->capacity : 256;
    while (new_capacity < needed) {
        if (new_capacity > (size_t)-1 / 2) {
            return false;
        }
        new_capacity *= 2;
    }
    new_data = (char *)compilation_alloc(buffer->compilation, new_capacity);
    if (new_data == NULL) {
        return false;
    }
    if (buffer->data != NULL) {
        memcpy(new_data, buffer->data, buffer->length);
    }
    buffer->data = new_data;
    buffer->capacity = new_capacity;
    return true;
}

static bool append_bytes(JsonBuffer *buffer, const char *text, size_t length)
{
    if (!reserve(buffer, length)) {
        return false;
    }
    memcpy(buffer->data + buffer->length, text, length);
    buffer->length += length;
    buffer->data[buffer->length] = '\0';
    return true;
}

static bool append_char(JsonBuffer *buffer, char ch)
{
    return append_bytes(buffer, &ch, 1);
}

/* 写值（或对象字段名）前的逗号处理：字段名后的值，或容器首元素，不加逗号。 */
static bool prepare_element(JsonBuffer *buffer)
{
    if (buffer->after_key) {
        buffer->after_key = 0;
        return true;
    }
    if (buffer->depth == 0) {
        return true;
    }
    if (buffer->first_stack[buffer->depth - 1]) {
        buffer->first_stack[buffer->depth - 1] = 0;
        return true;
    }
    return append_char(buffer, ',');
}

static bool push_container(JsonBuffer *buffer, uint8_t kind)
{
    size_t new_capacity;
    uint8_t *new_stack;

    if (!prepare_element(buffer)) {
        return false;
    }
    if (buffer->depth == buffer->stack_capacity) {
        new_capacity = buffer->stack_capacity ? buffer->stack_capacity * 2 : 16;
        new_stack = (uint8_t *)compilation_alloc_array(buffer->compilation,
                                                       new_capacity, 2);
        if (new_stack == NULL) {
            return false;
        }
        if (buffer->container_stack != NULL) {
            memcpy(new_stack, buffer->container_stack, buffer->stack_capacity);
            memcpy(new_stack + new_capacity, buffer->first_stack, buffer->stack_capacity);
        }
        buffer->container_stack = new_stack;
        buffer->first_stack = new_stack + new_capacity;
        buffer->stack_capacity = new_capacity;
    }
    buffer->container_stack[buffer->depth] = kind;
    buffer->first_stack[buffer->depth] = 1;
    buffer->depth++;
    return true;
}

static bool pop_container(JsonBuffer *buffer, uint8_t kind, char close)
{
    if (buffer == NULL || buffer->depth == 0 ||
        buffer->container_stack[buffer->depth - 1] != kind) {
        return false; /* begin/end 不配对 */
    }
    buffer->depth--;
    return append_char(buffer, close);
}

bool json_begin_object(JsonBuffer *buffer)
{
    if (!push_container(buffer, 0)) {
        return false;
    }
    return append_char(buffer, '{');
}

bool json_end_object(JsonBuffer *buffer)
{
    return pop_container(buffer, 0, '}');
}

bool json_begin_array(JsonBuffer *buffer)
{
    if (!push_container(buffer, 1)) {
        return false;
    }
    return append_char(buffer, '[');
}

bool json_end_array(JsonBuffer *buffer)
{
    return pop_container(buffer, 1, ']');
}

bool json_key(JsonBuffer *buffer, const char *key)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;

    if (buffer == NULL || key == NULL) {
        return false;
    }
    if (buffer->depth == 0 || buffer->container_stack[buffer->depth - 1] != 0) {
        return false; /* 字段名只能出现在对象中 */
    }
    if (!prepare_element(buffer)) {
        return false;
    }
    if (!append_char(buffer, '"')) {
        return false;
    }
    for (i = 0; key[i] != '\0'; ++i) {
        unsigned char ch = (unsigned char)key[i];
        if (ch == '"' || ch == '\\') {
            if (!append_char(buffer, '\\') || !append_char(buffer, (char)ch)) {
                return false;
            }
        } else if (ch < 0x20) {
            char escape[6];
            escape[0] = '\\';
            escape[1] = 'u';
            escape[2] = '0';
            escape[3] = '0';
            escape[4] = hex[ch >> 4];
            escape[5] = hex[ch & 0x0f];
            if (!append_bytes(buffer, escape, sizeof(escape))) {
                return false;
            }
        } else {
            if (!append_char(buffer, (char)ch)) {
                return false;
            }
        }
    }
    if (!append_bytes(buffer, "\":", 2)) {
        return false;
    }
    buffer->after_key = 1;
    return true;
}

bool json_string_value(JsonBuffer *buffer, const char *value)
{
    static const char hex[] = "0123456789abcdef";
    size_t i;

    if (buffer == NULL || value == NULL) {
        return false;
    }
    if (!prepare_element(buffer)) {
        return false;
    }
    if (!append_char(buffer, '"')) {
        return false;
    }
    for (i = 0; value[i] != '\0'; ++i) {
        unsigned char ch = (unsigned char)value[i];
        switch (ch) {
        case '"':
            if (!append_bytes(buffer, "\\\"", 2)) {
                return false;
            }
            break;
        case '\\':
            if (!append_bytes(buffer, "\\\\", 2)) {
                return false;
            }
            break;
        case '\b':
            if (!append_bytes(buffer, "\\b", 2)) {
                return false;
            }
            break;
        case '\f':
            if (!append_bytes(buffer, "\\f", 2)) {
                return false;
            }
            break;
        case '\n':
            if (!append_bytes(buffer, "\\n", 2)) {
                return false;
            }
            break;
        case '\r':
            if (!append_bytes(buffer, "\\r", 2)) {
                return false;
            }
            break;
        case '\t':
            if (!append_bytes(buffer, "\\t", 2)) {
                return false;
            }
            break;
        default:
            if (ch < 0x20) {
                char escape[6];
                escape[0] = '\\';
                escape[1] = 'u';
                escape[2] = '0';
                escape[3] = '0';
                escape[4] = hex[ch >> 4];
                escape[5] = hex[ch & 0x0f];
                if (!append_bytes(buffer, escape, sizeof(escape))) {
                    return false;
                }
            } else {
                /* UTF-8 多字节原样输出 */
                if (!append_char(buffer, (char)ch)) {
                    return false;
                }
            }
            break;
        }
    }
    return append_char(buffer, '"');
}

bool json_int_value(JsonBuffer *buffer, long long value)
{
    char temp[32];

    if (!prepare_element(buffer)) {
        return false;
    }
    snprintf(temp, sizeof(temp), "%lld", value);
    return append_bytes(buffer, temp, strlen(temp));
}

bool json_uint_value(JsonBuffer *buffer, unsigned long long value)
{
    char temp[32];

    if (!prepare_element(buffer)) {
        return false;
    }
    snprintf(temp, sizeof(temp), "%llu", value);
    return append_bytes(buffer, temp, strlen(temp));
}

bool json_bool_value(JsonBuffer *buffer, bool value)
{
    if (!prepare_element(buffer)) {
        return false;
    }
    return append_bytes(buffer, value ? "true" : "false", value ? 4 : 5);
}

bool json_null_value(JsonBuffer *buffer)
{
    if (!prepare_element(buffer)) {
        return false;
    }
    return append_bytes(buffer, "null", 4);
}

bool json_raw_value(JsonBuffer *buffer, const char *raw)
{
    if (raw == NULL) {
        return false;
    }
    if (!prepare_element(buffer)) {
        return false;
    }
    return append_bytes(buffer, raw, strlen(raw));
}

bool json_span_value(JsonBuffer *buffer, const SourceSpan *span)
{
    if (span == NULL) {
        return json_null_value(buffer);
    }
    if (!json_begin_object(buffer)) {
        return false;
    }
    if (span->file != NULL) {
        if (!json_key(buffer, "file") || !json_string_value(buffer, span->file)) {
            return false;
        }
    }
    if (!json_key(buffer, "line") ||
        !json_uint_value(buffer, span->line) ||
        !json_key(buffer, "column") ||
        !json_uint_value(buffer, span->column) ||
        !json_key(buffer, "offset") ||
        !json_uint_value(buffer, span->offset) ||
        !json_key(buffer, "length") ||
        !json_uint_value(buffer, span->length)) {
        return false;
    }
    return json_end_object(buffer);
}

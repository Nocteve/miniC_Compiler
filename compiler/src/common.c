#include "minic/common.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/*
 * 块式内存区：按需追加大块，块间用链表串联。
 * 所有块在 compilation_destroy 时统一释放。
 */
typedef struct ArenaChunk {
    struct ArenaChunk *next;
    size_t used;
    size_t capacity;
    /* 柔性数组成员紧跟在头之后 */
} ArenaChunk;

#define ARENA_CHUNK_HEADER sizeof(ArenaChunk)
#define ARENA_CHUNK_MIN (size_t)(64 * 1024)
#define ARENA_ALIGN 16

struct Compilation {
    SourceFile source;
    ArenaChunk *first_chunk;
    ArenaChunk *current_chunk;
};

static size_t align_up(size_t size)
{
    return (size + (ARENA_ALIGN - 1)) & ~(size_t)(ARENA_ALIGN - 1);
}

void *compilation_alloc(Compilation *compilation, size_t size)
{
    size_t aligned;

    if (compilation == NULL) {
        return NULL;
    }
    aligned = align_up(size == 0 ? 1 : size);
    if (aligned < size) {
        return NULL; /* 溢出 */
    }
    if (compilation->current_chunk == NULL ||
        compilation->current_chunk->capacity - compilation->current_chunk->used < aligned) {
        size_t chunk_size = aligned + align_up(ARENA_CHUNK_HEADER);
        ArenaChunk *chunk;

        if (chunk_size < aligned) {
            return NULL;
        }
        if (chunk_size < ARENA_CHUNK_MIN) {
            chunk_size = ARENA_CHUNK_MIN;
        }
        chunk = (ArenaChunk *)calloc(1, chunk_size);
        if (chunk == NULL) {
            return NULL;
        }
        chunk->next = NULL;
        chunk->used = 0;
        chunk->capacity = chunk_size - ARENA_CHUNK_HEADER;

        if (compilation->current_chunk != NULL) {
            compilation->current_chunk->next = chunk;
        } else {
            compilation->first_chunk = chunk;
        }
        compilation->current_chunk = chunk;
        /* 头之后按 ARENA_ALIGN 对齐分配 */
        chunk->used = align_up(ARENA_CHUNK_HEADER) - ARENA_CHUNK_HEADER;
    }
    {
        ArenaChunk *chunk = compilation->current_chunk;
        unsigned char *base = (unsigned char *)chunk;
        void *result = base + ARENA_CHUNK_HEADER + chunk->used;
        chunk->used += aligned;
        return result;
    }
}

void *compilation_alloc_array(Compilation *compilation, size_t count, size_t element_size)
{
    if (element_size != 0 && count > (size_t)-1 / element_size) {
        return NULL;
    }
    return compilation_alloc(compilation, count * element_size);
}

Compilation *compilation_create(const char *file_name, const char *source_text)
{
    Compilation *compilation;

    if (source_text == NULL) {
        return NULL;
    }
    /* 先拿一块零内存放 Compilation 本身 */
    compilation = (Compilation *)calloc(1, sizeof(Compilation));
    if (compilation == NULL) {
        return NULL;
    }
    compilation->source.file_name = compilation_strdup(compilation, file_name != NULL ? file_name : "<unknown>");
    compilation->source.text = compilation_strdup(compilation, source_text);
    if (compilation->source.file_name == NULL || compilation->source.text == NULL) {
        compilation_destroy(compilation);
        return NULL;
    }
    compilation->source.length = strlen(compilation->source.text);
    return compilation;
}

void compilation_destroy(Compilation *compilation)
{
    if (compilation == NULL) {
        return;
    }
    {
        ArenaChunk *chunk = compilation->first_chunk;
        while (chunk != NULL) {
            ArenaChunk *next = chunk->next;
            free(chunk);
            chunk = next;
        }
    }
    free(compilation);
}

const SourceFile *compilation_source(const Compilation *compilation)
{
    if (compilation == NULL) {
        return NULL;
    }
    return &compilation->source;
}

char *compilation_strndup(Compilation *compilation, const char *text, size_t length)
{
    char *copy;

    if (text == NULL) {
        return NULL;
    }
    copy = (char *)compilation_alloc(compilation, length + 1);
    if (copy == NULL) {
        return NULL;
    }
    memcpy(copy, text, length);
    copy[length] = '\0';
    return copy;
}

char *compilation_strdup(Compilation *compilation, const char *text)
{
    if (text == NULL) {
        return NULL;
    }
    return compilation_strndup(compilation, text, strlen(text));
}

char *compilation_vsprintf(Compilation *compilation, const char *format, va_list args)
{
    va_list measure;
    int needed;
    char *buffer;

    if (format == NULL) {
        return NULL;
    }
    va_copy(measure, args);
    needed = vsnprintf(NULL, 0, format, measure);
    va_end(measure);
    if (needed < 0) {
        return NULL;
    }
    buffer = (char *)compilation_alloc(compilation, (size_t)needed + 1);
    if (buffer == NULL) {
        return NULL;
    }
    vsnprintf(buffer, (size_t)needed + 1, format, args);
    return buffer;
}

char *compilation_sprintf(Compilation *compilation, const char *format, ...)
{
    va_list args;
    char *result;

    va_start(args, format);
    result = compilation_vsprintf(compilation, format, args);
    va_end(args);
    return result;
}

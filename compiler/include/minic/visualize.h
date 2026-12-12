#ifndef MINIC_VISUALIZE_H
#define MINIC_VISUALIZE_H

#include <stdbool.h>
#include <stddef.h>

#include "minic/ast.h"

bool visualize_ast_svg(const AstProgram *program,
                       const char *path,
                       char *error,
                       size_t error_size);

#endif

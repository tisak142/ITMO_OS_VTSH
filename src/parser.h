#pragma once

#include <stddef.h>

typedef enum {
    OP_ALWAYS,  /* first command or ; */
    OP_AND,     /* && */
    OP_OR       /* || */
} Operator;

typedef struct {
    Operator before;
    char **argv; /* NULL-terminated, owns its strings */
    size_t argc;
    size_t capacity;
} Command;

typedef struct {
    Command *commands;
    size_t count;
    size_t capacity;
} Plan;

/* Returns 0 on success; 1 on allocation failure; 2 on syntax error.
 * On failure, frees the partial plan and sets error to a static message. */
int parse_line(const char *line, Plan *plan, const char **error);
void plan_free(Plan *plan);

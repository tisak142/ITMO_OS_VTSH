#include "parser.h"

#include <ctype.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* Grow an array geometrically; check both arithmetic and allocation. */
static void *grow_array(void *old, size_t *capacity, size_t needed,
                        size_t element_size) {
    if (needed <= *capacity)
        return old;
    if (needed > SIZE_MAX / element_size)
        return NULL;
    size_t next = *capacity ? *capacity : 8;
    while (next < needed) {
        if (next > SIZE_MAX / 2) {
            next = needed;
            break;
        }
        next *= 2;
    }
    if (next > SIZE_MAX / element_size)
        next = needed;
    void *result = realloc(old, next * element_size);
    if (result)
        *capacity = next;
    return result;
}

static Command *add_command(Plan *plan, Operator before) {
    Command *array = grow_array(plan->commands, &plan->capacity,
                                plan->count + 1, sizeof(*array));
    if (!array)
        return NULL;
    plan->commands = array;
    Command *cmd = &array[plan->count++];
    *cmd = (Command){.before = before};
    return cmd;
}

static int add_word(Command *cmd, const char *start, size_t len) {
    char **array = grow_array(cmd->argv, &cmd->capacity,
                              cmd->argc + 2, sizeof(*array));
    if (!array)
        return -1;
    cmd->argv = array;
    char *word = strndup(start, len);
    if (!word)
        return -1;
    cmd->argv[cmd->argc++] = word;
    cmd->argv[cmd->argc] = NULL;
    return 0;
}

void plan_free(Plan *plan) {
    for (size_t i = 0; i < plan->count; ++i) {
        Command *cmd = &plan->commands[i];
        for (size_t j = 0; j < cmd->argc; ++j)
            free(cmd->argv[j]);
        free(cmd->argv);
    }
    free(plan->commands);
    *plan = (Plan){0};
}

int parse_line(const char *line, Plan *plan, const char **error) {
    *plan = (Plan){0};
    *error = NULL;
    const char *p = line;
    Command *cmd = NULL;
    Operator before = OP_ALWAYS;
    int code = 2;

    while (*p) {
        if (isspace((unsigned char)*p)) {
            ++p;
            continue;
        }
        if (strchr(";&|<>", *p)) {
            Operator op;
            size_t width = 1;
            if (*p == ';') {
                op = OP_ALWAYS;
            } else if (*p == '&' && p[1] == '&') {
                op = OP_AND;
                width = 2;
            } else if (*p == '|' && p[1] == '|') {
                op = OP_OR;
                width = 2;
            } else {
                *error = "unsupported operator (only ;, &&, || are available)";
                goto fail;
            }
            if (!cmd) {
                *error = "expected command before operator";
                goto fail;
            }
            before = op;
            cmd = NULL;
            p += width;
            continue;
        }

        const char *start = p;
        while (*p && !isspace((unsigned char)*p) && !strchr(";&|<>", *p))
            ++p;
        if (!cmd) {
            cmd = add_command(plan, before);
            if (!cmd)
                goto no_memory;
        }
        if (add_word(cmd, start, (size_t)(p - start)) != 0)
            goto no_memory;
    }

    if (plan->count != 0 && !cmd) {
        *error = "expected command after operator";
        goto fail;
    }
    return 0;

no_memory:
    code = 1;
    *error = "not enough memory to parse command";
fail:
    plan_free(plan);
    return code;
}

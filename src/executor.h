#pragma once

#include <stdbool.h>
#include "parser.h"

typedef struct {
    int status;
    bool should_exit;
} ShellState;

void execute_plan(const Plan *plan, ShellState *state);

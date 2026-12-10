#include "vtsh.h"
#include "parser.h"
#include "executor.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

const char *vtsh_prompt(void) {
    return "vtsh> ";
}

/* Interactive Ctrl-C must not kill the shell itself. No SA_RESTART:
 * getline can return EINTR, and waitpid is retried in the executor. */
static void on_sigint(int signal_number) {
    (void)signal_number;
}

static int setup_interactive_signals(void) {
    struct sigaction action = {.sa_handler = on_sigint};
    if (sigemptyset(&action.sa_mask) == -1 ||
        sigaction(SIGINT, &action, NULL) == -1)
        return -1;
    action.sa_handler = SIG_IGN;
    return sigaction(SIGQUIT, &action, NULL);
}

int vtsh_run(void) {
    ShellState state = {0};
    char *line = NULL;
    size_t capacity = 0;
    int interactive = isatty(STDIN_FILENO);

    /* Avoid reading ahead from stdin that is inherited by external programs. */
    if (setvbuf(stdin, NULL, _IONBF, 0) != 0) {
        fprintf(stderr, "vtsh: cannot configure stdin\n");
        return 1;
    }
    if (interactive && setup_interactive_signals() == -1) {
        perror("vtsh: sigaction");
        return 1;
    }

    while (!state.should_exit) {
        if (interactive) {
            fputs(vtsh_prompt(), stdout);
            fflush(stdout);
        }
        errno = 0;
        ssize_t length = getline(&line, &capacity, stdin);
        if (length == -1) {
            if (errno == EINTR) {
                clearerr(stdin);
                if (interactive) {
                    putchar('\n');
                    state.status = 130;
                }
                continue;
            }
            if (feof(stdin)) {
                if (interactive)
                    putchar('\n');
            } else {
                perror("vtsh: getline");
                state.status = 1;
            }
            break;
        }
        if (memchr(line, '\0', (size_t)length)) {
            fprintf(stderr, "vtsh: syntax error: NUL byte in input\n");
            state.status = 2;
            continue;
        }
        if (length > 0 && line[length - 1] == '\n')
            line[length - 1] = '\0';

        Plan plan;
        const char *error;
        int result = parse_line(line, &plan, &error);
        if (result != 0) {
            fprintf(stderr, "vtsh: %s%s\n", result == 2 ? "syntax error: " : "", error);
            state.status = result;
            continue;
        }
        execute_plan(&plan, &state);
        plan_free(&plan);
    }
    free(line);
    return state.status;
}

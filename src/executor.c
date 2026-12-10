#include "executor.h"

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <stdint.h>

extern char **environ;

static int builtin_cd(const Command *cmd) {
    if (cmd->argc > 2) {
        fprintf(stderr, "vtsh: cd: expected at most one directory\n");
        return 2;
    }
    const char *path = cmd->argc == 2 ? cmd->argv[1] : getenv("HOME");
    if (!path) {
        fprintf(stderr, "vtsh: cd: HOME is not set\n");
        return 1;
    }
    if (chdir(path) == -1) {
        fprintf(stderr, "vtsh: cd: %s: %s\n", path, strerror(errno));
        return 1;
    }
    return 0;
}

static int builtin_exit(const Command *cmd, ShellState *state) {
    int status = state->status;
    if (cmd->argc > 2) {
        fprintf(stderr, "vtsh: exit: expected at most one status\n");
        return 2;
    }
    if (cmd->argc == 2) {
        char *end;
        errno = 0;
        long n = strtol(cmd->argv[1], &end, 10);
        if (errno || end == cmd->argv[1] || *end || n < 0 || n > 255) {
            fprintf(stderr, "vtsh: exit: expected integer from 0 to 255\n");
            return 2;
        }
        status = (int)n;
    }
    state->should_exit = true;
    return status;
}

/* execve does not search PATH or invoke /bin/sh on ENOEXEC.
 * Search explicitly so plain text without shebang is never interpreted. */
static int exec_program(char *const argv[]) {
    const char *name = argv[0];
    if (strchr(name, '/')) {
        execve(name, argv, environ);
        return errno;
    }

    const char *path = getenv("PATH");
    if (!path)
        path = "/bin:/usr/bin";
    size_t name_len = strlen(name);
    int denied = 0;

    for (const char *start = path;;) {
        const char *end = strchr(start, ':');
        size_t len = end ? (size_t)(end - start) : strlen(start);
        /* An empty PATH component denotes the current directory. */
        if (len > SIZE_MAX - name_len - 2)
            return ENAMETOOLONG;
        char *candidate = malloc(len + name_len + 2);
        if (!candidate)
            return ENOMEM;
        if (len) {
            memcpy(candidate, start, len);
            candidate[len] = '/';
            memcpy(candidate + len + 1, name, name_len + 1);
        } else {
            memcpy(candidate, name, name_len + 1);
        }
        execve(candidate, argv, environ);
        int err = errno;
        free(candidate);
        if (err == EACCES)
            denied = err;
        else if (err != ENOENT && err != ENOTDIR)
            return err;
        if (!end)
            break;
        start = end + 1;
    }
    return denied ? denied : ENOENT;
}

static int reset_child_signals(void) {
    struct sigaction action = {.sa_handler = SIG_DFL};
    if (sigemptyset(&action.sa_mask) == -1 ||
        sigaction(SIGINT, &action, NULL) == -1 ||
        sigaction(SIGQUIT, &action, NULL) == -1)
        return -1;
    return 0;
}

static int execute_external(const Command *cmd) {
    pid_t pid = fork();
    if (pid == -1) {
        perror("vtsh: fork");
        return 1;
    }
    if (pid == 0) {
        if (reset_child_signals() == -1) {
            perror("vtsh: sigaction");
            _exit(1);
        }
        int err = exec_program(cmd->argv);
        fprintf(stderr, "vtsh: %s: %s\n", cmd->argv[0], strerror(err));
        _exit(err == ENOENT || err == ENOTDIR ? 127 : 126);
    }

    int status;
    pid_t result;
    do {
        result = waitpid(pid, &status, 0);
    } while (result == -1 && errno == EINTR);
    if (result == -1) {
        perror("vtsh: waitpid");
        return 1;
    }
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    if (WIFSIGNALED(status))
        return 128 + WTERMSIG(status);
    return 1;
}

static int execute_command(const Command *cmd, ShellState *state) {
    if (strcmp(cmd->argv[0], "cd") == 0)
        return builtin_cd(cmd);
    if (strcmp(cmd->argv[0], "exit") == 0)
        return builtin_exit(cmd, state);
    return execute_external(cmd);
}

void execute_plan(const Plan *plan, ShellState *state) {
    for (size_t i = 0; i < plan->count && !state->should_exit; ++i) {
        const Command *cmd = &plan->commands[i];
        if (cmd->before == OP_AND && state->status != 0)
            continue;
        if (cmd->before == OP_OR && state->status == 0)
            continue;
        /* A skipped command does not fork and does not change status. */
        state->status = execute_command(cmd, state);
    }
}

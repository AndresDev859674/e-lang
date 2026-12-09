#include "toolchain.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

char *ess_shell_quote(const char *text)
{
    size_t i;
    size_t extra = 0;
    size_t size;
    char *out;
    char *p;

    for (i = 0; text[i] != '\0'; ++i) {
        extra += text[i] == '\'' ? 4 : 1;
    }
    size = extra + 3; /* opening quote, closing quote, NUL */
    out = (char *)malloc(size);
    if (out == NULL) {
        return NULL;
    }
    p = out;
    *p++ = '\'';
    for (i = 0; text[i] != '\0'; ++i) {
        if (text[i] == '\'') {
            memcpy(p, "'\\''", 4);
            p += 4;
        } else {
            *p++ = text[i];
        }
    }
    *p++ = '\'';
    *p = '\0';
    return out;
}

int ess_tool_available(const char *name)
{
    char *quoted = ess_shell_quote(name);
    char command[512];
    int status;

    if (quoted == NULL) {
        return 0;
    }
    snprintf(command, sizeof(command), "command -v %s >/dev/null 2>&1", quoted);
    status = system(command);
    free(quoted);
    return status == 0;
}

int ess_run_command(const char *command)
{
    return system(command) == 0;
}

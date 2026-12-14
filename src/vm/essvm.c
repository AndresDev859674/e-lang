#include "bytecode.h"
#include "vm.h"

#include <stdio.h>

static void usage(FILE *stream)
{
    fprintf(stream, "usage: essvm <program.essb>\n");
}

int main(int argc, char **argv)
{
    Bytecode bc;
    char err[256];
    int exit_code = 0;

    if (argc != 2 || argv[1][0] == '-') {
        usage(argc == 2 ? stderr : stdout);
        return argc == 2 ? 1 : 0;
    }
    if (!bytecode_read(argv[1], &bc, err, sizeof(err))) {
        fprintf(stderr, "essvm: %s\n", err);
        return 1;
    }
    if (!vm_run(&bc, &exit_code, err, sizeof(err))) {
        fprintf(stderr, "essvm: %s\n", err);
        bytecode_free(&bc);
        return 1;
    }
    bytecode_free(&bc);
    return exit_code;
}

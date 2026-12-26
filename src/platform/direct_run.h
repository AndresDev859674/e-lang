#ifndef ESS_DIRECT_RUN_H
#define ESS_DIRECT_RUN_H

#include "target.h"

#include <stddef.h>

/* Returns 1 when -dr can execute this target on the host OS. */
int direct_run_target_supported(const EssTarget *target);

/* Compiles one program image in memory and runs it with argv
 * [program_path, args...]. On success returns 1 and stores the child exit
 * status in *exit_status; on failure returns 0 with a one-line reason in err. */
int direct_run_execute(const EssTarget *target, const char *asm_text,
                       size_t asm_len, const char *program_path,
                       int arg_count, char *const *args,
                       int *exit_status, char *err, size_t err_size);

#endif /* ESS_DIRECT_RUN_H */

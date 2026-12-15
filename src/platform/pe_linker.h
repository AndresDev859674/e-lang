#ifndef ESS_PE_LINKER_H
#define ESS_PE_LINKER_H

#include <stddef.h>

/* Links a NASM COFF object into a PE32 (is_64 == 0) or PE32+ (is_64 != 0)
 * executable with an Import Address Table for kernel32.dll.
 * Returns 1 on success; on failure writes a one-line reason to err. */
int pe_link_coff(const char *obj_path, const char *exe_path, int is_64,
                 char *err, size_t err_size);

#endif /* ESS_PE_LINKER_H */

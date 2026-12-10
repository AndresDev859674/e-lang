#ifndef ESS_PLATFORM_INTERNAL_H
#define ESS_PLATFORM_INTERNAL_H

#include "platform.h"

extern const EssPlatformOps platform_linux_ops;
extern const EssPlatformOps platform_freestanding_ops;
extern const EssPlatformOps platform_x86_32_ops;
extern const EssPlatformOps platform_x86_16_ops;
extern const EssPlatformOps platform_arm32_ops;
extern const EssPlatformOps platform_riscv64_ops;
extern const EssPlatformOps platform_win32_ops;
extern const EssPlatformOps platform_win64_ops;
extern const EssPlatformOps platform_mips32_ops;
extern const EssPlatformOps platform_mips64_ops;
extern const EssPlatformOps platform_ppc32_ops;
extern const EssPlatformOps platform_ppc64_ops;

/* 16-bit flat-binary configuration: load origin and boot-sector padding. */
void platform_x86_16_set_config(unsigned load_origin, int boot_sector);
void platform_x86_16_config(unsigned *load_origin, int *boot_sector);

#endif /* ESS_PLATFORM_INTERNAL_H */

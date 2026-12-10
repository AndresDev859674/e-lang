#include "platform.h"

#include "platform_internal.h"

static const EssPlatformOps *active_ops = &platform_linux_ops;

void platform_set_target(EssTargetId target)
{
    switch (target) {
    case ESS_TARGET_X86_64_FREESTANDING:
        active_ops = &platform_freestanding_ops;
        break;
    case ESS_TARGET_X86_32:
        active_ops = &platform_x86_32_ops;
        break;
    case ESS_TARGET_X86_16:
        active_ops = &platform_x86_16_ops;
        break;
    case ESS_TARGET_ARM32:
        active_ops = &platform_arm32_ops;
        break;
    case ESS_TARGET_RISCV64:
        active_ops = &platform_riscv64_ops;
        break;
    case ESS_TARGET_WIN32:
        active_ops = &platform_win32_ops;
        break;
    case ESS_TARGET_WIN64:
        active_ops = &platform_win64_ops;
        break;
    case ESS_TARGET_MIPS32:
        active_ops = &platform_mips32_ops;
        break;
    case ESS_TARGET_MIPS64:
        active_ops = &platform_mips64_ops;
        break;
    case ESS_TARGET_PPC32:
        active_ops = &platform_ppc32_ops;
        break;
    case ESS_TARGET_PPC64:
        active_ops = &platform_ppc64_ops;
        break;
    case ESS_TARGET_X86_64_LINUX:
    default:
        active_ops = &platform_linux_ops;
        break;
    }
}

void platform_emit_program_entry(FILE *out, const char *entry_label)
{
    active_ops->emit_program_entry(out, entry_label);
}

void platform_emit_exit_helper(FILE *out)
{
    active_ops->emit_exit_helper(out);
}

void platform_emit_write_helper(FILE *out)
{
    active_ops->emit_write_helper(out);
}

void platform_emit_io_helpers(FILE *out)
{
    active_ops->emit_io_helpers(out);
}

void platform_emit_net_helpers(FILE *out)
{
    active_ops->emit_net_helpers(out);
}

void platform_emit_process_helpers(FILE *out)
{
    active_ops->emit_process_helpers(out);
}

void platform_emit_arena_helpers(FILE *out)
{
    active_ops->emit_arena_helpers(out);
}

int platform_assemble_and_link(const char *asm_path, const char *obj_path,
                               const char *exe_path)
{
    return active_ops->assemble_and_link(asm_path, obj_path, exe_path);
}

/* Host default when --target is not given. Windows hosts (_WIN32, incl.
 * MSYS2 MinGW) produce native PE executables; POSIX hosts keep x86-64
 * Linux. 32-bit Windows hosts select win32. */
const char *platform_default_target_name(void)
{
#ifdef _WIN32
# ifdef _WIN64
    return "win64";
# else
    return "win32";
# endif
#else
    return "x86_64-linux";
#endif
}

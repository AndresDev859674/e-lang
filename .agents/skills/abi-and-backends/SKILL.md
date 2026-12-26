---
name: abi-and-backends
description: Exact calling conventions, register allow-lists, stack frame layouts, syscall numbers, platform helper ABIs, toolchains, and endianness rules for all 12 E// targets plus bytecode, with guidance for adding or changing a target/backend.
---

# E// ABIs, backends, and platform layers

Read this before changing a code generator, calling convention, stack frame,
register table, syscall/platform helper, linker invocation, or endianness
handling. The authoritative source is `src/target.c`, `src/target.h`, each
`src/codegen/codegen_*.c`, and each `src/platform/platform_*.c`; keep this skill
in sync with them.

## 1. Target table (`src/target.c` / `src/target.h`)

`EssTarget` fields: `id`, `name`, `summary`, `pointer_bytes`, `little_endian`,
`nasm_syntax` (1 = NASM, 0 = GNU `as`), `registers` allow-list,
`register_count`, `codegen` function pointer. `target_lookup` resolves
`--target=<name>`; `target_default()` is `x86_64-linux`; host default is
`platform_default_target_name()` in `src/platform/platform.c` (`win64` on
`_WIN32 && _WIN64`, `win32` on 32-bit `_WIN32`, else `x86_64-linux`).

| Target | Pointer | Endian | Slot bytes | Syntax / codegen | Platform layer | Toolchain / output |
| --- | --- | --- | --- | --- | --- | --- |
| `x86_64-linux` | 8 | little | 8 | NASM / `codegen_x86_64` | `platform_linux.c` | `nasm -f elf64` + `ld`, static ELF64 |
| `x86_64-freestanding` | 8 | little | 8 | NASM / `codegen_x86_64` | `platform_freestanding.c` | `nasm -f elf64` + `ld`, ELF64, port 0xE9 |
| `x86_32` | 4 | little | 4 | NASM / `codegen_x86_32` | `platform_x86_32.c` | `nasm -f elf32` + `ld -m elf_i386`, ELF32 |
| `x86_16` | 2 | little | 2 | NASM `-f bin` / `codegen_x86_16` | `platform_x86_16.c` | flat `.COM` or `--boot` 512-byte sector |
| `arm32` | 4 | little | 8 | GNU as / `codegen_arm32` | `platform_arm32.c` | `arm-none-eabi-as` + `ld -Ttext=0x10000` |
| `riscv64` | 8 | little | 8 | GNU as / `codegen_riscv64` | `platform_riscv64.c` | `riscv64-{elf,linux-gnu}-as/ld -Ttext=0x80000000` |
| `win32` | 4 | little | 4 | NASM `-f win32` / `codegen_x86_32` | `platform_win32.c` | `nasm` + builtin PE32 (or `ld`/`zig`), `.exe` |
| `win64` | 8 | little | 8 | NASM `-f win64` / `codegen_x86_64` (MS ABI) | `platform_win64.c` | `nasm` + builtin PE32+ (or `ld`/`zig`), `.exe` |
| `mips32` | 4 | big | 4 | GNU as / `codegen_mips` | `platform_mips.c` | `mips-linux-gnu-as` + `ld`, ELF32 |
| `mips64` | 8 | big | 8 | GNU as / `codegen_mips` | `platform_mips.c` | `mips64-linux-gnuabi64-as` + `ld`, ELF64 |
| `ppc32` | 4 | big | 4 | GNU as / `codegen_ppc` | `platform_ppc.c` | `powerpc-linux-gnu-as` + `ld`, ELF32 |
| `ppc64` | 8 | big | 8 | GNU as / `codegen_ppc` | `platform_ppc.c` | `powerpc64-linux-gnu-as` + `ld`, ELF64 |

`target_slot_bytes()` returns 2 for `x86_16`, 4 for `x86_32`/`win32`/`mips32`/
`ppc32`, and 8 otherwise (note ARM32/RISC-V slots are 8 bytes even though their
pointers are 4 bytes). `target_supports_no_nasm()` is true only for
`x86_64-linux` and `win64` (`emit_x86_64_bin.c`).

Register allow-lists validated by the analyzer for `reg <name>` declarations
(`target_valid_register`):

- **x86-64 (`x86_64-linux`, `x86_64-freestanding`, `win64`)**: `rax rbx rcx rdx
  rsi rdi r8 r9 r10 r11 r12 r13 r14 r15`. (`rbp`/`rsp` are frame/stack and not
  user-bindable.)
- **x86-32 (`x86_32`, `win32`)**: `eax ebx ecx edx esi edi ebp`.
- **x86-16**: `ax bx cx dx si di bp`.
- **ARM32**: `r0..r12 fp lr`.
- **RISC-V64**: `a0..a7 s0..s11 t0..t6 x5 x6 x7 x28 x29 x30 x31`.
- **MIPS**: `zero at v0 v1 a0..a3 t0..t9 s0..s7 k0 k1 gp sp fp ra s8`
  (names without `$`).
- **PowerPC**: `r0..r31 lr` (r2 reserved by ABI, not emitted by backend).

Register-bound variables live in the physical register and consume no analyzer
slot. `--endian` default is derived from `EssTarget.little_endian` in `main.c`.

## 2. Calling conventions and stack frame layouts

All user functions (`emit_function`) materialize parameters into analyzer slots
on entry, so parameters behave like locals (assignable, movable, passable).
Falling off the end returns 0 (`ret;` returns 0). Slot `s` (0-based) lives at
the offset below; `slot_offset(s) = slot_bytes * (s + 1)`.

### x86-64 System V — `x86_64-linux`, `x86_64-freestanding`

- **User-call args**: `rdi, rsi, rdx, rcx, r8, r9`, then stack. Return `rax`.
  Outgoing call area is 16-byte aligned; extra args at callee `[rbp+16+8*(i-6)]`.
- **Raw Linux syscall ABI** (helpers in `platform_linux.c`): number `rax`,
  args `rdi, rsi, rdx, r10, r8, r9`, result `rax`, clobbers `rcx`/`r11`.
  (Note 4th syscall arg is `r10`, while E// user calls use `rcx`.)
- **Prologue**: `push rbp; mov rbp, rsp; sub rsp, stack_bytes` (if nonzero).
  **Slots**: `[rbp - 8*(s+1)]`. Scope blocks `sub rsp, N` with N a multiple of 16
  and restore with `add rsp, N`. **Epilogue**: `mov rsp, rbp; pop rbp; ret`.
- **Entry**: `_start` reads `argc` at `[rsp]`, `argv` at `rsp+8`, stores into
  `ess_argc`/`ess_argv`, calls `main`, passes return in `rdi` to `ess_exit`
  (`exit_group` 60). Freestanding `_start` calls `main` then `ess_exit`.
- **Session helper context**: `rdx = base`, `rcx = &used`, `r8 = capacity`.
  Syscall thunks are thin; `ess_sys_run` preserves `rbx`, `r12-r15`.

### x86-64 Microsoft x64 — `win64`

- `codegen_x86_64.c` with `ms_abi = 1` (`codegen_x86_64_set_ms_abi(1)`).
- **User-call args**: `rcx, rdx, r8, r9`, then stack; return `rax`; caller
  reserves 32-byte shadow space and keeps `rsp` 16-byte aligned before `call`.
  Extra args at callee `[rbp + 48 + 8*(i-4)]` (8 return + 8 saved rbp + 32
  shadow). Callee-preserved: `rbx`, `rbp`, `rdi`, `rsi`, `rsp`, `r12-r15`.
- **Prologue/epilogue/slots**: same as x86-64 above.
- **Entry**: `_start` aligns stack, reserves 32 shadow bytes, calls `main`,
  passes `eax` to `ExitProcess`.

### x86-32 / Win32 — `x86_32`, `win32`

- **User-call args**: all pushed/evaluated on the stack (cdecl order); return
  `eax`. Outgoing frame aligned to 16; callee loads `[ebp+8+4*i]`.
- **Prologue**: `push ebp; mov ebp, esp; sub esp, stack_bytes`.
  **Slots**: `[ebp - 4*(s+1)]`. **Epilogue**: `mov esp, ebp; pop ebp; ret`.
- **Linux syscalls** (`platform_x86_32.c`): `eax` number, `ebx/ecx/edx/esi/edi`
  args, `int 0x80`, result `eax`. Helpers use E//-style registers:
  `ess_sys_write(fd=ebx, buf=ecx, len=edx)`, etc.
- **Win32** (`platform_win32.c`): entry `_main`; Win32 API uses stdcall
  (right-to-left args, callee pops) with decorated `_Name@N` symbols; generated
  E// calls keep the compiler's internal stack ABI and helper wrappers translate
  to stdcall. Session helper context: `edx=base`, `ecx=&used`, `esi=capacity`.

### x86-16 — `x86_16`

- **Value model**: 16-bit values, slots 2 bytes; 32/64-bit memory accesses are
  rejected by the backend's checker. Pointers are 16-bit offsets from load
  origin.
- **User-call args**: stack words, left-to-right into `arg_count*2` bytes;
  return `ax`. Callee loads `[bp+4+2*i]`.
- **Prologue**: `push bp; mov bp, sp; sub sp, stack_bytes`.
  **Slots**: `[bp - 2*(s+1)]`. **Epilogue**: `mov sp, bp; pop bp; ret`.
- **Entry**: `_start` jumps over data, sets `ds=cs`, calls `main`. Load origin
  `0x100` (`.COM`, `--org`) or `0x7C00` (`--boot`, pads to 510 bytes + `0xAA55`).
- Helpers use `cx=fd, si=buf, di=len` for write (13-bit BIOS teletype) and
  return `ax` (`-1` on unsupported).

### ARM32 — `arm32` (AAPCS, little-endian)

- **User-call args**: `r0-r3`, remaining args on stack; return `r0`. Frame
  pointer `r11`; scratch `r1-r3`; `r0` is accumulator/return. Outgoing frame is
  8-byte aligned; extras are compacted to `sp + (i-4)*4`.
- **Prologue**: `push {r11, lr}; mov r11, sp; sub sp, sp, #stack_bytes`.
  **Slots**: `[r11 - 8*(s+1)]` (8-byte slots). **Epilogue**:
  `mov sp, r11; pop {r11, pc}`; each function ends with `.ltorg`.
- **Entry**: `_start` sets `sp = 0x00100000`, `bl main`, branches to `ess_exit`.
  Platform comments document parameters above 3 as read at
  `[r11 + (8 + 4*i)]` — verify/preserve that exact contract if touching
  multi-argument calls.

### RISC-V 64 — `riscv64` (little-endian, RV64IMAC lp64)

- **User-call args**: `a0-a7`, then stack; return `a0`; frame pointer `s0`;
  scratch `t0-t3`. Outgoing call area 16-byte aligned; extras at
  `s0 + 16 + 8*(i-8)` in callee.
- **Prologue**: `addi sp, sp, -16; sd s0, 0(sp); sd ra, 8(sp); mv s0, sp;`
  then `addi sp, sp, -stack_bytes`. **Slots**: `-8*(s+1)(s0)`.
  **Epilogue**: `mv sp, s0; ld s0, 0(sp); ld ra, 8(sp); addi sp, sp, 16; ret`.
- **Entry**: `_start` sets `sp = 0x87F00000`, `call main`, `j ess_exit`.

### MIPS32/MIPS64 — `mips32`, `mips64` (big-endian Linux)

- **User-call args**: `$a0-$a3`, then stack; return `$v0`; accumulator `$v0`;
  scratch `$t0-$t3`; frame pointer `$fp`; return address `$ra`; `$sp` 16-byte
  aligned. Extras at `$fp + 16 + slot_bytes*(i-4)` in callee. Every branch/jump
  delay slot must be explicitly filled with `nop`; file starts `.set noreorder`.
- **Prologue**: `sp -= 16; store $ra at 8($sp); store $fp at 0($sp); move $fp,
  $sp; sp -= stack_bytes`. **Slots**: `-$slot_bytes*(s+1)($fp)`.
  **Epilogue**: `move $sp, $fp; load $fp, 0($sp); load $ra, 8($sp); sp += 16;
  jr $ra; nop`.
- **Syscall ABI**: number in `$v0`, args `$a0-$a3`, `syscall`, result `$v0`,
  error flag `$a3` (Linux MIPS convention).
- **Entry**: `_start` loads argc from `0($sp)`, argv from `4/8($sp)`, `jal
  entry; nop`, then `jal ess_exit; nop`.

### PowerPC32/PPC64 — `ppc32`, `ppc64` (big-endian Linux)

- **User-call args**: `r3-r10`, then stack; return `r3`; accumulator `r3`;
  scratch `r4-r7`; stack pointer `r1`; frame pointer `r31`; link register `lr`.
  Outgoing area 16-byte aligned; extras at `frame_size + slot_bytes*(i-8)` from
  `r31` in callee.
- **Prologue**: `mflr r0`; `frame_size = max(32, (16 + stack_bytes + 15) & ~15)`;
  `r1 -= frame_size`; save `r0`/`r31` at `8(r1)`/`16(r1)` (64-bit `std`) or
  `4(r1)`/`8(r1)` (32-bit `stw`); `mr r31, r1`.
- **Slots**: `-slot_bytes*(s+1)(r31)`. **Epilogue**: `mr r1, r31`; restore
  saved `lr` and `r31` matching the prologue; `mtlr r0`; `r1 += frame_size`;
  `blr`.
- **Syscall ABI**: number in `r0`, args `r3-r8`, `sc`, result `r3`; Linux
  returns `-errno` in `r3`. No delay slot.
- **Entry**: `_start` reads initial `argc`/`argv` from `0(r1)` / `r1+4|8`,
  stores globals, `bl entry`; `r3` holds status; `li r0, 1; sc`.

## 3. Syscall numbers and platform helper ABI

Every executable gets all helper symbols emitted, whether used or not. Feature
limits are enforced by analyzer/codegen diagnostics for high-level constructs,
and unsupported helpers return `-1` at runtime.

### x86-64 Linux (`platform_linux.c`)

`rax` number, `rdi/rsi/rdx/r10/r8/r9` args, `syscall`, result `rax`:

| Helper | Syscall | Number | Key args / notes |
| --- | --- | --- | --- |
| `ess_exit` | `exit_group` | 60 | `rdi` status |
| `ess_sys_write` | `write` | 1 | `rdi` fd, `rsi` buf, `rdx` len |
| `ess_sys_open` | `open` | 2 | `rdi` path, `rsi` flags, mode fixed `420` (`0644`) |
| `ess_sys_read` | `read` | 0 | `rdi` fd, `rsi` buf, `rdx` len |
| `ess_sys_close` | `close` | 3 | `rdi` fd |
| `ess_arena_create` | `mmap` | 9 | `rdi` size; PROT 3, MAP 0x22 (`MAP_PRIVATE\|MAP_ANONYMOUS`), fd -1, offset 0; exits 1 on failure |
| `ess_arena_destroy` | `munmap` | 11 | `rdi` base, `rsi` size |
| `ess_sys_socket` | `socket` | 41 | `rdi` domain, `rsi` type, `rdx` protocol |
| `ess_sys_accept` | `accept` | 43 | `rdi` fd, `rsi` addr, `rdx` addrlen |
| `ess_sys_bind` | `bind` | 49 | `rdi` fd, `rsi` addr, `rdx` len |
| `ess_sys_listen` | `listen` | 50 | `rdi` fd, `rsi` backlog |
| `ess_sys_setsockopt` | `setsockopt` | 54 | `rdi` fd, `rsi` level, `rdx` optname, `r10` optval, `r8` optlen |
| `ess_sys_run` | `fork`/`execve`/`wait4` | 57/59/61 | `rdi` command string; runs `/bin/sh -c`; returns child status or 1; saves `rbx`, `r12-r15` |

Open flags examples: `O_RDONLY=0`, `O_WRONLY=1`, `O_RDWR=2`, `O_CREAT=64`,
`O_TRUNC=512`, `O_APPEND=1024`; `577 = O_WRONLY|O_CREAT|O_TRUNC`. `@high`
session runtime helpers (`ess_arena_alloc_ctx`, `ess_str_from_bytes`,
`ess_str_concat`, `ess_vec_new`, etc.) use session context `rdx=base`,
`rcx=&used`, `r8=capacity`.

### x86-64 freestanding (`platform_freestanding.c`)

No syscalls. `ess_sys_write` outputs bytes to QEMU/Bochs debug port `0xE9`;
`ess_exit` is `cli; hlt` loop; arena is a static `.bss` region (65536 bytes,
bump reset on create/destroy); file/process/socket helpers return `-1`.
`_start` has no argc/argv setup (`ess_argc`/`ess_argv` are zero).

### x86-32 Linux (`platform_x86_32.c`)

`eax` number, `ebx/ecx/edx/esi/edi` args, `int 0x80`; helpers use
`ebx=arg0, ecx=arg1, edx=arg2` per generated calls:

| Helper | Syscall | Number |
| --- | --- | --- |
| `ess_exit` | `exit` | 1 |
| `ess_sys_read` | `read` | 3 |
| `ess_sys_write` | `write` | 4 |
| `ess_sys_open` | `open` | 5 (mode fixed 420 in `edx`) |
| `ess_sys_close` | `close` | 6 |

Arena is a static 65536-byte bump region; net/process helpers return `-1`.

### x86-16 (`platform_x86_16.c`)

BIOS/DOS only: `ess_sys_write` loops `int 0x10` with `ah=0x0E`, `bx=7`, input
`cx=fd (ignored), si=buf, di=len`; `ess_exit` is `int 0x21` with `ax=0x4C00` for
`.COM`, or `cli; hlt` loop for `--boot`. Arena is a static 16-KiB region at
`0x5000` (max allocation 16384, overflow exits). I/O/net/process helpers return
`ax = -1` and are rejected by the backend where unsupported.

### ARM32 (`platform_arm32.c`)

No syscalls; VersatilePB PL011 UART0 data register `0x101F1000` used by
`ess_sys_write` (`r0=fd`, `r1=buf`, `r2=len`). `ess_exit` is an infinite branch;
static 65536-byte `.bss` arena; I/O/net/process helpers return `-1` (`r0`);
`_start` sets stack `0x00100000`; linked at `0x10000`; little-endian.

### RISC-V 64 (`platform_riscv64.c`)

No syscalls; NS16550 UART transmit at `0x10000000`; `ess_sys_write` takes
`a0=fd`, `a1=buf`, `a2=len`. `ess_exit` is a jump loop; static 65536-byte arena;
I/O/net/process helpers return `a0=-1`; `_start` sets `sp=0x87F00000`; linked at
`0x80000000`; little-endian.

### Windows 32-bit (`platform_win32.c`)

No raw syscalls; wrappers call `kernel32.dll` with stdcall decorated imports:
`_GetStdHandle@4`, `_WriteFile@20`, `_VirtualAlloc@16`, `_VirtualFree@12`,
`_ExitProcess@4`, `_CreateFileA@28`, `_ReadFile@20`, `_CloseHandle@4`.
Entry `_main`. `ess_sys_write` takes `ebx=fd, ecx=buf, edx=len`; std handles use
`STD_OUTPUT_HANDLE=-11`, `STD_ERROR_HANDLE=-12`; `CreateFileA` opens read-only
with `GENERIC_READ=0x80000000`, `OPEN_EXISTING=3`, `FILE_ATTRIBUTE_NORMAL=0x80`,
share mode 3; returns -1 on failure. Arena uses `VirtualAlloc` with
`MEM_COMMIT|MEM_RESERVE=0x3000`, `PAGE_READWRITE=4`; `VirtualFree` with
`MEM_RELEASE=0x8000`. Net/process helpers return `-1`. Little-endian.

### Windows 64-bit (`platform_win64.c`)

Same kernel32 behavior with Microsoft x64 ABI and undecorated imports:
`GetStdHandle`, `WriteFile`, `VirtualAlloc`, `VirtualFree`, `ExitProcess`,
`CreateFileA`, `ReadFile`, `CloseHandle`; entry `_start`; 32-byte shadow space
and 16-byte stack alignment before every call; `ESS` write helper receives
`rcx=fd, rdx=buf, r8=len`; same handle/flag constants as win32; net/process
return -1. Little-endian.

### MIPS Linux (`platform_mips.c`)

Big-endian Linux MIPS syscalls: number in `$v0`, args `$a0-$a3`, `syscall`,
result `$v0`, error flag `$a3`. **MIPS32 o32 base 4000**: exit `4001`, read
`4003`, write `4004`, open `4005`, close `4006`. **MIPS64 n64 base 5000**: exit
`5001`, read `5003`, write `5004`, open `5005`, close `5006`. Open mode fixed
420. Delay slots filled with `nop`; `.set noreorder`; net/process helpers
return `-1`; static 65536-byte `.bss` arena. Entry `_start` reads argc/argv from
`$sp`; toolchains report tool failures as their own diagnostics.

### PowerPC Linux (`platform_ppc.c`)

Big-endian Linux PowerPC: syscall number `r0`, args `r3-r8`, `sc`, result `r3`,
failure `-errno`. Numbers: exit `1`, read `3`, write `4`, open `5` (mode `r5` =
420), close `6`. Net/process helpers return `-1`; static 65536-byte `.bss`
arena; no delay slots. Entry captures argc/argv from `0(r1)` and `4/8(r1)`.

### Bytecode VM (`src/vm/`, `src/codegen/codegen_bytecode.c`)

Target-independent slot machine: each instruction is one opcode plus four
64-bit operands (`BCInstr`), `.essb` raw format begins with `"ESSB"`.
Opcodes: `OP_NOP`, `OP_CONST`, `OP_MOV`, `OP_ADD`, `OP_SUB`, `OP_STR`,
`OP_ALLOC`, `OP_INDEX_LOAD`, `OP_INDEX_STORE`, `OP_ARENA_BEGIN`,
`OP_ARENA_END`, `OP_AND_IMM`, `OP_SHL_IMM`, `OP_OR`, `OP_NEG`, `OP_NOT`,
`OP_BNOT`, `OP_JMP`, `OP_JE`, `OP_CALL`, `OP_FRET`, `OP_WRITE`, `OP_RET`,
`OP_HALT`. `OP_CALL` snapshots the slot file (max depth 64). Socket/process
helpers and target-specific hardware features are unsupported by the VM subset;
`--vm` compiles in memory and exits with `main`'s status.

## 4. Endianness rules

- Program default is little-endian on the host/target unless overridden by
  `--endian=big|little`; the flag is derived from
  `EssTarget.little_endian` (`0` for `mips32`, `mips64`, `ppc32`, `ppc64`; `1`
  for all x86, ARM32, RISC-V). It affects unannotated scalars wider than 8 bits,
  plain pointer targets, and unannotated bitstructs.
- Explicit **`be_*`/`le_*`** scalar types (`be_u16`, `le_u32`, etc.) and typed
  pointers (`ptr<be_u16>`) always carry their declared storage order. The
  backend stores in that order and swaps to logical value on load; swap width is
  the storage width: <=8 bits no swap, 9–16 bits 2-byte swap (`rol`/`rev` or
  MIPS/PPC/VM helper), 17–32 bits 4-byte (`bswap`), 33–64 bits 8-byte (`bswap`).
  Bytecode VM does byte-order-aware typed loads/stores and bitpacking.
  `x86_16` rejects swaps wider than 16 bits.
- **`@endian(big|little)`** on `bitstruct`: big means field 0 is the most
  significant field, little means field 0 is least significant; `pad` bits are
  always zero. For direct `bitpack` values and stores, the bitstruct's own
  annotation wins over `--endian`; unannotated bitstructs follow the program
  default. `be_*`/`le_*` and explicit bitstruct annotations are unaffected by
  `--endian`.
- Native backends keep computation in host/target register order and swap only
  at memory/bitpack boundaries. Do not assume a big-endian target needs a
  `be_*` swap; check `little_endian` and the storage helper in the backend.
  Pixel/data byte emission (`raw { ... }`, string bytes) stays byte-for-byte
  unless a typed endian store is used.
- `--endian` parsing in `main.c` accepts `--endian=little`, `--endian=big`,
  and `--endian little|big`.

## 5. Platform layer contract (`src/platform/`)

`EssPlatformOps` (`platform_internal.h`) provides:
`emit_program_entry`, `emit_exit_helper`, `emit_write_helper`,
`emit_io_helpers`, `emit_net_helpers`, `emit_process_helpers`,
`emit_arena_helpers`, `assemble_and_link`. `platform.c` dispatches by
`EssTargetId`; each `platform_*.c` exports an `..._ops` struct and its
functions. Keep OS/firmware/toolchain details out of code generators: codegens
emit calls to `ess_sys_*`, `ess_arena_*`, `ess_exit`, string/vec/session helpers,
and platform files decide the ABI/syscalls/toolchain.

`toolchain.c` owns shell quoting (`ess_shell_quote`: POSIX single-quote and
`_WIN32` cmd double-quote escaping), `ess_tool_available`, `ess_run_command`,
`-l`/`-L` collection (`ess_add_link_library/path`), and linker selection:
ELF link args via `ess_link_elf_args`, Windows link dispatch via
`ess_link_windows` (`--linker=builtin|zig|ld` or `ESS_LINKER`, default
`builtin` = `pe_link_coff` from `pe_linker.c`). GNU targets use
`ess_tool_available` fallbacks (e.g. RISC-V `riscv64-linux-gnu-*` then
`riscv64-elf-*`).

## 6. Adding or changing a target/backend

1. Add `EssTargetId` value and table row in `src/target.c`/`target.h` (name,
   summary, pointer bytes, `little_endian`, `nasm_syntax`, register list,
   codegen function). Update `platform_set_target` and default target logic if
   needed.
2. Create/update `src/codegen/codegen_<arch>.c/.h` and add sources to `Makefile`
   (`SRCS`/headers). Implement value model, prologue/epilogue, slot offsets,
   param materialization, calls, lvalue/aggregate copying, endian swaps,
   control flow, builtins, arena/session helpers, and target limits with clear
   `check_expr`/`check_stmt` errors.
3. Create/update `src/platform/platform_<...>.c` and declare its ops in
   `platform_internal.h`; implement program entry, exit, write, IO, net,
   process, arena, and `assemble_and_link`. Mark unsupported helpers `-1`.
4. Update `src/target.c` summary, `Makefile` tests (`test-targets`,
   `test-*-cross`), `docs/12-PORTING-GUIDE.rst`, `docs/08-SYSCALLS-AND-ABI.rst`
   and `README.md` target lists.
5. Only add `-nn` support if you implement the machine-code emitter for that
   format; otherwise keep `target_supports_no_nasm` false and preserve the
   clear error message on other targets.
6. Verify: `make clean && make && make test`, `make test-cross`,
   `--emit-asm` for the new target, link/run under QEMU/Wine where available,
   and endian tests (`make test-endian`, `test-structs-cross`,
   `test-switch-cross`). Check generated assembly for both 32- and 64-bit
   variants of multi-width backends (MIPS, PPC, x86).

## 7. Common pitfalls

- Register allow-list names are bare (`$` omitted for MIPS; ARM `fp`/`lr`
  aliases included; x86-64 excludes `rbp`/`rsp`).
- 32-bit MIPS/PPC use 4-byte slots; MIPS/PPC 64-bit use 8; ARM/RISC-V always 8.
- MIPS branch/jump delay slots must always be filled with `nop`; forgetting one
  changes control flow silently. PPC uses `blr`/`b`/`bl` without delay slots.
- PPC syscall ABI uses `r3-r8` for args and `r3` result; E// user calls use
  `r3-r10`. Don't conflate them.
- x86-64 syscall arg 4 is `r10`; E// user-call arg 4 is `rcx`; Win64 4th arg is
  `r9` and needs 32-byte caller shadow space.
- Session context registers differ per backend (`rdx/rcx/r8` x86-64,
  `edx/ecx/esi` x86-32, etc.); update helpers and callers together.
- Endianness is per target and per type/annotation; verify with
  `examples/endian_test.ess` and cross struct/switch tests, not just x86-64.
- Unsupported helpers still must exist as symbols (or be rejected earlier);
  generated code assumes every referenced helper resolves.

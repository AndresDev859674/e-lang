.. _12-porting-guide:

==================
12 — Porting Guide
==================

E// keeps OS and object-format details behind ``src/platform.h``, and keeps the front end independent of the target. A target is selected at runtime with ``--target=<name>``; ``src/target.c`` holds the target table and dispatches to one of several code generators, while ``src/platform.c`` dispatches the platform hooks. This chapter describes those boundaries and the checklist for adding another architecture.

.. _1-current-targets:

1. Current targets
------------------

+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| Target                                        | Status               | Object format                                                                      | Toolchain                                                                         |
+===============================================+======================+====================================================================================+===================================================================================+
| x86-64 Linux (``x86_64-linux``, default)      | implemented          | ELF64 static executable                                                            | ``nasm -f elf64`` + ``ld``                                                        |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| x86-64 freestanding (``x86_64-freestanding``) | implemented          | ELF64, halt loop, static ``.bss`` arena                                            | ``nasm -f elf64`` + ``ld``                                                        |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| x86-32 (``x86_32``)                           | implemented          | ELF32 static executable                                                            | ``nasm -f elf32`` + ``ld -m elf_i386``                                            |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| x86-16 real mode (``x86_16``)                 | implemented          | flat ``.COM`` (``org 0x100``) or 512-byte boot sector (``--boot``, ``org 0x7C00``) | ``nasm -f bin``                                                                   |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| ARMv7 (``arm32``)                             | implemented          | ELF32 at ``0x10000``                                                               | ``arm-none-eabi-as`` + ``arm-none-eabi-ld``                                       |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| RISC-V 64 (``riscv64``)                       | implemented          | ELF64 at ``0x80000000``                                                            | ``riscv64-elf-as`` + ``riscv64-elf-ld`` (falls back from ``riscv64-linux-gnu-*``) |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| Windows 32-bit (``win32``)                    | implemented          | PE32 executable (``.exe``), kernel32.dll                                           | ``nasm -f win32`` + builtin PE linker (``ld`` or ``zig``)                         |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| Windows 64-bit (``win64``)                    | implemented          | PE32+ executable (``.exe``), kernel32.dll                                          | ``nasm -f win64`` + builtin PE linker (``ld`` or ``zig``)                         |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| MIPS32 (``mips32``)                           | implemented          | ELF32 big-endian Linux MIPS                                                        | ``mips-linux-gnu-as`` + ``mips-linux-gnu-ld``; delay slots                        |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| MIPS64 (``mips64``)                           | implemented          | ELF64 big-endian Linux MIPS                                                        | ``mips64-linux-gnuabi64-as`` + ``mips64-linux-gnuabi64-ld``                       |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| PowerPC 32 (``ppc32``)                        | implemented          | ELF32 big-endian Linux PowerPC                                                     | ``powerpc-linux-gnu-as`` + ``powerpc-linux-gnu-ld``; ``sc``                       |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| PowerPC 64 (``ppc64``)                        | implemented          | ELF64 big-endian Linux PowerPC                                                     | ``powerpc64-linux-gnu-as`` + ``powerpc64-linux-gnu-ld``; ``sc``                   |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+
| E// bytecode                                  | implemented (subset) | raw ``.essb``                                                                      | built into ``essc`` / ``essvm``                                                   |
+-----------------------------------------------+----------------------+------------------------------------------------------------------------------------+-----------------------------------------------------------------------------------+

The non-x86-64 backends implement the core language: integers, pointers, arithmetic and comparisons, ``if``/``while``, arenas with ``alloc``, indexed byte/word/dword access, ``raw``, ``asm``, and target-appropriate output via ``sys_write``. Session-backed ``str``/``vec<T>`` and the socket/process helpers remain available only on the x86-64 backends; other targets reject those constructs with a one-line diagnostic. The x86-16 backend additionally truncates values to 16 bits and rejects 32/64-bit memory accesses.

The compiler itself is hosted C99. On POSIX-like hosts it needs ``nasm`` for the native x86 target and ``ld`` for ELF targets; Windows targets use the built-in PE linker by default, so only ``nasm`` is required (``--linker=ld`` or ``--linker=zig`` selects an external linker). On Windows hosts, build under MSYS2/MinGW (``_WIN32``, with ``_WIN64`` on 64-bit hosts) with NASM and ``kernel32.dll``. The default target is ``x86_64-linux`` on POSIX, ``win64`` on 64-bit Windows, and ``win32`` on 32-bit Windows. The *generated* programs are what the target table describes.

Windows targets
~~~~~~~~~~~~~~~

``win32`` reuses ``codegen_x86_32``; ``win64`` reuses ``codegen_x86_64`` with
``codegen_x86_64_set_ms_abi(1)``.

* **win32**: NASM ``-f win32``; the built-in PE linker by default
  (``--linker=ld`` uses ``ld -m i386pe -e _main ... -lkernel32``);
  process entry ``_main``; Win32 API symbols are ``_Name@N`` stdcall
  (e.g. ``_GetStdHandle@4``, ``_WriteFile@20``, ``_VirtualAlloc@16``,
  ``_VirtualFree@12``, ``_ExitProcess@4``); arguments are pushed right-to-left
  and callee-popped; output is PE ``.exe``. Verified shapes are
  ``examples/hello.ess`` and ``examples/arena_test.ess`` with ``--emit-asm``
  and PE linking, plus Wine execution when available.
* **win64**: NASM ``-f win64``; the built-in PE linker by default
  (``--linker=ld`` uses ``ld -m i386pep -e _start ... -lkernel32``);
  Microsoft x64 ABI: RCX/RDX/R8/R9 integer args, stack args above shadow,
  32-byte shadow space, 16-byte stack alignment; kernel32.dll imports are
  undecorated (``GetStdHandle``, ``WriteFile``, ``VirtualAlloc``,
  ``VirtualFree``, ``ExitProcess``, ``CreateFileA``, ``ReadFile``,
  ``CloseHandle``); output is PE32+ ``.exe``.

Built-in PE linker
~~~~~~~~~~~~~~~~~~

``src/platform/pe_linker.c`` (``pe_link_coff``) is a strict-C99 COFF reader
and PE32/PE32+ writer. It parses the NASM object's section table, symbol table
(with auxiliary entries), and relocation records; aggregates ``.text``,
``.data``, ``.rdata``/``.rodata``, and ``.bss``; applies AMD64
``REL32``/``ADDR64``/``ADDR32``/``ADDR32NB`` (including ``REL32_1``..``REL32_5``)
and i386 ``DIR32``/``DIR32NB``/``REL32`` relocations; resolves the entry
symbol (``_start`` for win64, ``_main`` for win32, with ``main`` fallbacks);
and emits a PE image with one kernel32 import descriptor, INT, IAT,
hint/name entries, and per-import jump thunks (``jmp [IAT]`` on i386,
``jmp [rip+disp]`` on x86-64).

Linker selection is ``--linker=builtin|zig|ld`` (also ``ESS_LINKER``), with
``builtin`` as the default; ``src/platform/toolchain.c`` owns the dispatch
(``ess_link_windows``). Windows release packages come in three shapes:

* **standard** (``windows-amd64``, ``windows-386``): ``essc.exe``,
  ``essvm.exe``, ``nasm.exe``, ``LICENSE.nasm``, ``LICENSE``, ``README.md``.
* **-zig** (``windows-amd64-zig``, ``windows-386-zig``): the standard set plus
  ``zig.exe``, ``LICENSE.zig``, and a minimal ``zig/lib/std/`` marker
  directory (the full Zig library tree is not bundled).
* **-minimal** (``windows-amd64-minimal``, ``windows-386-minimal``):
  ``essc.exe``, ``essvm.exe``, ``LICENSE``, ``README.md`` only.

Syscall-backed core, arenas (``VirtualAlloc``/``VirtualFree`` on Windows,
static checkpoint arenas on MIPS/PowerPC where noted by the platform layer),
``sys_write``, and arena scope teardown work; session-backed ``str``/``vec<T>``
and socket/process helpers remain limited as in section 1.

MIPS targets
~~~~~~~~~~~~

``mips32`` and ``mips64`` reuse ``codegen_mips.c``. GNU MIPS assembly uses
``$v0`` return/accumulator, ``$a0``-``$a3`` argument registers, ``$sp``,
``$ra``, ``$fp``, ``$t0``-``$t3`` scratch, explicit ``nop`` in every branch or
jump delay slot, and ``.set noreorder``. Linux MIPS syscalls use ``syscall``
with number in ``$v0``, arguments in ``$a0``-``$a3``, result ``$v0``, error
flag ``$a3``; MIPS32 uses o32 ``__NR_*`` (base 4000), MIPS64 uses n64
``__NR_*`` (base 5000). ``reg`` names include ``v0``, ``v1``, ``a0``-``a3``,
``t0``-``t9``, ``s0``-``s8``, ``k0``/``k1``, ``gp``, ``sp``, ``fp``, ``ra``,
``at``, ``zero`` (without the leading ``$``). Targets are big-endian;
``EssTarget.little_endian`` is 0; ``le_*`` values are byte-reversed. Verified
example: ``examples/bare_mips32.ess``. Cross tools:
``mips-linux-gnu-as``/``mips-linux-gnu-ld`` or
``mips64-linux-gnuabi64-as``/``mips64-linux-gnuabi64-ld``; QEMU:
``qemu-mips`` / ``qemu-mips64``.

PowerPC targets
~~~~~~~~~~~~~~~

``ppc32`` and ``ppc64`` reuse ``codegen_ppc.c``. GNU PowerPC assembly uses
``r0``, stack pointer ``r1``, ``r3``-``r10`` argument/return registers,
``r3`` accumulator, frame pointer ``r31``, ``lr`` saved/restored with
``mflr``/``mtlr``, ``sc`` syscalls, and ``nop`` where useful. Linux PowerPC
syscall number is in ``r0``; arguments are ``r3``-``r8``; result is ``r3``;
errors are returned as negative errno. Syscalls include ``sc``; no delay slot
is inserted. ``reg`` names include ``r0``, ``r1``, ``r3``-``r31`` (``r2`` is
reserved by the platform ABI but not emitted by this backend). Targets are
Big-Endian; ``EssTarget.little_endian`` is 0; ``le_*`` values are
byte-reversed; ``be_*`` values need no conversion. Verified example:
``examples/bare_ppc32.ess``. Cross tools: ``powerpc-linux-gnu-as`` +
``powerpc-linux-gnu-ld`` or ``powerpc64-linux-gnu-as`` +
``powerpc64-linux-gnu-ld``; QEMU: ``qemu-ppc`` / ``qemu-ppc64``.

``make test-cross`` runs ``test-mips-ppc-asm`` (``mips32``, ``mips64``,
``ppc32``, ``ppc64``, ``examples/bare_mips32.ess``,
``examples/bare_ppc32.ess``), ``test-win32``, and ``test-win64`` in addition
to the existing x86/ARM/RISC-V checks; cross-link checks are skipped or
reported when matching MinGW/MIPS/PowerPC binutils are not installed.

Source inclusion
~~~~~~~~~~~~~~~~

``use "path/to/file.ess";`` is a lightweight top-level include. It recursively
splices another ``.ess`` source file's top-level contributions (in this
compiler, shared ``bitstruct`` layouts and any other top-level forms accepted
by the parser) into the same program; it is not an external build-system
dependency. Paths are normalized. A relative path first resolves against the
directory containing the file with the ``use`` directive, then against the
working directory, and finally against the compiler's own search root: the
directory that holds ``essc`` (portable layout, with ``lib/`` beside the
binary) or ``<prefix>/share/e-lang`` (prefix installs such as Nix). That last
tier is where the bundled ``lib/hash.ess`` and ``lib/crypto.ess`` live, so
``use "lib/hash.ess";`` compiles from any working directory. The main source
file itself counts as already active.

A canonical file is included at most once (diamond includes are deduplicated).
An include that reaches an already-active file on the current include chain is
rejected with ``circular include``; missing files are rejected with
``cannot open included file``. Included files may contain their own ``use``
directives, resolved relative to *their* directory. Errors inside an included
file are prefixed with that file's path. Circular rejection is verified by
``tests/fail_circular_a.ess`` / ``tests/fail_circular_b.ess``; a compiling,
running inclusion test is ``examples/use_test.ess`` + ``examples/use_lib.ess``,
and ``examples/crypto_hash_test.ess`` exercises the bundled modules through
this mechanism (``make test-lib``).

.. _2-the-platform-boundary:

2. The platform boundary
------------------------

``src/platform.h`` is the contract:

.. code-block:: c

   void platform_emit_program_entry(FILE *out, const char *entry_label);
   void platform_emit_exit_helper(FILE *out);
   void platform_emit_write_helper(FILE *out);
   void platform_emit_io_helpers(FILE *out);
   void platform_emit_net_helpers(FILE *out);
   void platform_emit_process_helpers(FILE *out);
   void platform_emit_arena_helpers(FILE *out);
   int platform_assemble_and_link(const char *asm_path, const char *obj_path,
                                  const char *exe_path);

Responsibilities:

- **``platform_emit_program_entry``** defines the process entry symbol, captures ``argc``/``argv`` if the ABI provides them, calls ``main``, and passes its return value to the exit helper.
- **``platform_emit_exit_helper``** terminates the process or target.
- **``platform_emit_write_helper``** implements ``sys_write``.
- **``platform_emit_io_helpers``** implements ``sys_open``, ``sys_read``, ``sys_close``.
- **``platform_emit_net_helpers``** implements socket, bind, listen, accept, setsockopt.
- **``platform_emit_process_helpers``** implements ``sys_run``.
- **``platform_emit_arena_helpers``** implements ``ess_arena_create``, ``ess_arena_destroy``, and ``ess_arena_overflow``.
- **``platform_assemble_and_link``** turns the emitted text into a target artifact.

The x86-64 backend calls every emitter unconditionally at the end of code generation. A new platform must therefore define **all** helper labels, even if some are stubs that trap or return an error. Otherwise the assembler fails on an undefined symbol.

The front end (lexer, parser, analyzer, AST, bytecode) contains no syscall numbers and no assembly syntax. ``main.c`` parses ``--target=<name>`` and consults ``src/target.c``; the resulting ``EssTarget`` supplies the code generator, register table, pointer width, and target byte order. ``platform_set_target()`` selects the matching ``EssPlatformOps`` table in ``src/platform.c``, so every backend calls the same ``platform_emit_*`` hooks without knowing which layer is active.

.. _3-what-is-target-independent:

3. What is target-independent
-----------------------------

- Tokens, AST, scopes, symbol resolution, moves, arena expiry.
- Integer widths and bitstruct field widths in the AST.
- Declared byte order (``ENDIAN_BIG``, ``ENDIAN_LITTLE``, ``ENDIAN_DEFAULT``) and ``@endian``.
- String storage and the ``Program.strings`` table.
- Slot numbering assigned by the analyzer.
- The bytecode instruction set and ``.essb`` reader/writer (modulo host endianness).

The analyzer assigns slots but does not know their physical size. It computes stack reservations in multiples of 16 bytes, which is an x86-64 convention; a new backend may ignore those numbers and define its own frame layout. It is target-aware for physical registers: ``analyzer_set_target()`` installs the selected architecture's register table, and an unavailable ``reg`` name is rejected with ``register '<name>' is not available on target '<target>'``.

.. _4-what-is-x86-64-specific:

4. What is x86-64-specific
--------------------------

The current native implementation bakes in:

- **64-bit slots.** ``[rbp - 8*(slot+1)]``, ``mov rax, [rbp-...]``, 64-bit arithmetic.
- **A stack frame.** ``push rbp; mov rbp, rsp; sub rsp, N``, with 16-byte alignment.
- **Fixed scratch registers.** ``rax`` accumulator, ``r11`` right operand, ``rdx`` index, ``rcx`` shifts, ``r10`` store address.
- **x86 instruction selection.** ``bswap``, ``rol``, ``setl``, ``div``, ``imul``, ``shr``.
- **Physical register names in the x86-64 backend.** The analyzer's default table accepts ``rax``…``r15``; ``--target`` replaces it with the selected architecture's table.
- **x86 opcode names.** ``opbin nop/int3/hlt/...`` maps to x86 bytes; ``raw`` emits bytes verbatim.
- **NASM syntax.** The output is NASM, not GAS or a custom assembler format.
- **ELF64.** ``nasm -f elf64`` and ``ld`` with ``_start``.
- **Little-endian host assumption.** ``endian_needs_swap()`` returns true only for big-endian declared values:

  .. code-block:: c

     static int endian_needs_swap(int endian, int width)
     {
         return endian == ENDIAN_BIG && width > 8; /* host is little-endian */
     }

These assumptions are contained in ``codegen_x86_64.c``; other backends define their own instruction selection and byte-order rules. A port must address each of them explicitly in its own backend.

.. _5-adding-a-native-backend:

5. Adding a native backend
--------------------------

.. _step-1-define-the-target-abi:

Step 1 — Define the target ABI
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Write down:

- word size and pointer width (16/32/64),
- endianness of the target,
- register set and calling convention,
- stack growth direction and alignment,
- syscall or firmware interface,
- object format and entry symbol.

For a 16-bit target, pointer width 16 (or 20-bit segmented addressing) conflicts with the AST's 64-bit ``long long`` constants and 64-bit slots. You will need a backend-specific value model, not a mechanical translation.

.. _step-2-add-a-code-generator:

Step 2 — Add a code generator
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Create ``src/codegen_<arch>.c`` and ``.h`` with the same shape as ``codegen_x86_64``:

.. code-block:: c

   int codegen_<arch>(FILE *out, const Program *program, char *err, size_t err_size);

It should:

1. Emit string data in the target's format.
2. Emit the entry sequence via ``platform_emit_program_entry``.
3. Walk ``Program.functions`` and emit each function.
4. Implement ``Stmt`` kinds: let, reg, assign, index store, call, ret, block, arena, raw, asm, if, while.
5. Implement ``Expr`` kinds: int, string, ident, index, alloc, move, binary, bitpack, builtin.
6. Apply byte order at the correct boundaries.
7. Emit all platform helpers.

Reuse the analyzer. Do not duplicate name resolution or ownership checks.

For a target without x86 register names, add its table to ``src/target.c`` and install it from ``main.c``; ``analyzer_set_target()`` then validates ``reg`` declarations from that table. The backend maps the accepted names to operand sizes in its own ``reg_of_size`` helper (ARM registers are always 32-bit, RISC-V registers 64-bit, x86-16 registers 16-bit).

.. _step-3-add-a-platform-layer:

Step 3 — Add a platform layer
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Create ``src/platform_<target>.c`` implementing every function in ``platform.h``.

A minimal freestanding example:

.. code-block:: c

   void platform_emit_program_entry(FILE *out, const char *entry_label)
   {
       fprintf(out, "global _start\n_start:\n");
       fprintf(out, "    call %s\n", entry_label);
       fprintf(out, "    jmp ess_exit\n");
   }

   void platform_emit_exit_helper(FILE *out)
   {
       fprintf(out, "ess_exit:\n");
       fprintf(out, "    cli\n.hang:\n");
       fprintf(out, "    hlt\n");
       fprintf(out, "    jmp .hang\n");
   }

   void platform_emit_write_helper(FILE *out)
   {
       /* Map sys_write to a UART, framebuffer, or BIOS teletype. */
       fprintf(out, "ess_sys_write:\n");
       fprintf(out, "    ; target-specific output\n");
       fprintf(out, "    ret\n");
   }

The other helpers can be stubs if the language surface does not use them, but they must exist. For example, ``sys_open`` on bare metal could return ``-1``:

.. code-block:: nasm

   ess_sys_open:
       mov rax, -1
       ret

Arenas on bare metal cannot use ``mmap``. Use a static region:

.. code-block:: nasm

   section .bss
   ess_heap: resb 65536
   ess_heap_used: resq 1

and make ``ess_arena_create`` return ``ess_heap`` while ignoring the requested size, or maintain a simple bump allocator inside the static region. ``ess_arena_destroy`` becomes a no-op or resets the bump pointer. Document the capacity semantics; they will differ from Linux.

.. _step-4-wire-the-compiler:

Step 4 — Wire the compiler
~~~~~~~~~~~~~~~~~~~~~~~~~~

``main.c`` currently does:

.. code-block:: c

   asm_path = with_suffix(output, ".asm");
   obj_path = with_suffix(output, ".o");
   asm_file = fopen(asm_path, "w");
   codegen_x86_64(asm_file, program, err, sizeof(err));
   ...
   linked = platform_assemble_and_link(asm_path, obj_path, output);

``--target=<name>`` (or ``--target <name>``) is implemented, with ``x86_64-linux`` as the default. It selects a code generator from ``src/target.c``, installs the target register table in the analyzer, and selects a platform layer in ``src/platform.c``. ``--org=<addr>`` and ``--boot`` configure the x86-16 flat-binary layout. ``--emit-asm``, ``--emit-bytecode``, and ``--vm`` remain target-independent.

.. _step-5-extend-the-build:

Step 5 — Extend the build
~~~~~~~~~~~~~~~~~~~~~~~~~

The Makefile compiles every ``src/*.c`` into ``essc`` except ``essvm.c``, so new backends and platform layers join the build automatically; the VM target keeps its explicit object list and remains independent of the front end. Runtime dispatch was chosen over compile-time selection: binary size grows, but one ``essc`` executable serves every target.

.. _step-6-define-the-object-link-step:

Step 6 — Define the object/link step
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``platform_assemble_and_link()`` owns the toolchain. Examples:

+--------------------+-------------------------------------------------------+-----------------------------------------+
| Target             | Assemble                                              | Link / finalize                         |
+====================+=======================================================+=========================================+
| x86-64 ELF         | ``nasm -f elf64 out.asm -o out.o``                    | ``ld out.o -o out``                     |
+--------------------+-------------------------------------------------------+-----------------------------------------+
| x86-32 ELF         | ``nasm -f elf32 out.asm -o out.o``                    | ``ld -m elf_i386 out.o -o out``         |
+--------------------+-------------------------------------------------------+-----------------------------------------+
| x86-16 flat binary | ``nasm -f bin out.asm -o out``                        | none                                    |
+--------------------+-------------------------------------------------------+-----------------------------------------+
| x86-16 ``.COM``    | ``nasm -f bin`` with ``org 0x100``                    | none                                    |
+--------------------+-------------------------------------------------------+-----------------------------------------+
| boot sector        | ``nasm -f bin`` with ``org 0x7C00``, 512-byte padding | none                                    |
+--------------------+-------------------------------------------------------+-----------------------------------------+
| ARM32              | target assembler, e.g. ``arm-none-eabi-as``           | ``arm-none-eabi-ld`` with linker script |
+--------------------+-------------------------------------------------------+-----------------------------------------+
| RISC-V 64          | ``riscv64-linux-gnu-as`` or ``clang -c``              | ``ld.lld`` / ``riscv64-linux-gnu-ld``   |
+--------------------+-------------------------------------------------------+-----------------------------------------+

For flat binaries, ignore ``obj_path`` or delete it. For firmware, use a linker script to place ``.text`` at the load address and define the entry symbol. For Linux on another architecture, keep ELF but change the syscall instruction and numbers.

.. _step-7-test-exact-behavior:

Step 7 — Test exact behavior
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

At minimum:

- Compile and run ``examples/hello.ess``, check stdout and exit 0.
- Compile ``examples/arena_test.ess``, check the five lines.
- Compile ``examples/ownership_test.ess``, check ``OK`` / ``ok``.
- Reject ``examples/fail_move.ess`` and ``examples/fail_scope.ess`` with one-line diagnostics.
- Compile ``examples/hw_test.ess`` and compare exact bytes if the target has equivalent raw opcodes.
- Compile ``examples/endian_test.ess`` and check ``be_*``/``le_*`` memory order.
- Run the bytecode tests unchanged; the VM should not depend on the native target.
- If the target has no sockets, skip ``net_echo.ess`` or stub it explicitly.

Add a make target that exercises the new backend, and keep the existing x86-64 targets green.

.. _6-porting-the-bytecode-vm:

6. Porting the bytecode VM
--------------------------

The VM is mostly portable C99, but not entirely:

- Slots are ``long long``; assume 64-bit two's complement.
- ``as_bytes()`` casts integers to pointers; pointer width must be at least the target's address width.
- ``OP_WRITE`` uses ``fwrite``, so no raw syscalls.
- ``bytecode_write``/``bytecode_read`` use ``fwrite``/``fread`` on host scalars. The ``.essb`` format is host-endian. Cross-endian files are not compatible.
- ``load_host``/``store_host`` explicitly build little-endian values, independent of host endianness, for typed pointer access.
- ``essvm.c`` uses only ``stdio.h`` and the VM modules; it does not link the compiler.

Porting the VM to a 32-bit host requires checking that slot values used as pointers fit and that ``long long`` is 64-bit (it is on all common C99 compilers, but verify).

.. _7-porting-the-compiler-host:

7. Porting the compiler host
----------------------------

The compiler is hosted C99. To build it on a new host:

- Ensure ``gcc``/``clang`` supports C99 and ``-std=c99 -Wall -Wextra -pedantic``.
- Provide ``nasm`` and ``ld`` for the target, or change ``platform_assemble_and_link``.
- Check ``system()`` behavior and shell quoting; the current link command is not shell-safe for arbitrary paths.
- If the host is big-endian, ``endian_needs_swap()`` is wrong and must be inverted. The AST/analyzer side is unaffected.
- The ``.essb`` writer is host-endian; decide whether to standardize on little-endian before shipping bytecode across hosts.

.. _8-freestanding-checklist:

8. Freestanding checklist
-------------------------

Bare-metal targets need more than a different assembler:

- [x] Define the entry point and load address (``_start`` at the ELF link address or the flat-binary ``org``).
- [x] Decide how ``argc``/``argv`` work: zeroed data symbols on freestanding targets; raw ``argc``/``argv`` from the process stack on Linux targets.
- [x] Replace ``ess_exit`` with a halt loop, DOS termination, or a syscall.
- [x] Replace ``ess_sys_write`` with UART, framebuffer, or BIOS output.
- [x] Stub or implement ``sys_open``, ``sys_read``, ``sys_close``, ``sys_run``, and the socket helpers.
- [x] Replace ``mmap``/``munmap`` arenas with a static region or a firmware allocator.
- [x] Define alignment and stack setup in the entry code (x86-16/ARM32/RISC-V initialize ``sp`` explicitly).
- [x] Decide whether ``raw``, ``opbin``, and ``asm`` are meaningful; they are emitted verbatim in the target's syntax.
- [x] Add a linker script or flat-binary padding rule (``-Ttext=...``, ``times 510-($-$$) db 0``).
- [x] Test on an emulator (QEMU is used by ``make test-cross`` for ARM32, RISC-V, and x86-16).

The ``platform.h`` contract says the parser, AST, analyzer, and code generators never emit system calls or choose an object format; keep that property in new backends. Syscall numbers and object formats belong in the platform layer.

.. _9-endianness-when-porting:

9. Endianness when porting
--------------------------

The model is:

- The **AST** records the declared byte order, not a host order.
- The **analyzer** resolves ``ENDIAN_DEFAULT`` to the program default (``--endian``).
- The **backend** decides whether a swap is needed for its target.
- The **platform** provides the swap instructions if the backend cannot emit them directly.

On a little-endian target, a big-endian declared value needs a swap and a little-endian one does not. On a big-endian target, the rule inverts. ``EssTarget.little_endian`` records the target property. Little-endian targets include x86-16/x86-32/x86-64, Windows ``win32``/``win64``, ARM32, RISC-V64; big-endian targets include MIPS32/MIPS64 (``mips32``/``mips64``) and PowerPC32/PowerPC64 (``ppc32``/``ppc64``). When no ``--endian`` is passed, the program default byte order follows ``EssTarget.little_endian``.

The implemented swaps are ``rol ax, 8`` on x86-16, ``rol``/``bswap`` on x86-32 and x86-64 (with ``bswap`` unsupported for 64-bit values on x86-32), ``rev``/``rev16`` on ARM32, a shift/mask byte loop on RISC-V, MIPS, and PowerPC. Big-endian targets swap when the resolved declared order is ``le_*`` / ``ENDIAN_LITTLE``; ``be_*`` / ``ENDIAN_BIG`` needs no swap. A new backend must derive the rule from its target rather than copy the x86-64 constant.

.. _10-common-porting-mistakes:

10. Common porting mistakes
---------------------------

- **Assuming 64-bit pointers.** The AST stores 64-bit constants; a 16-bit target needs truncation rules and a documented address model.
- **Reusing x86 register names.** ``reg rax x: u64`` will not work on ARM; validate or translate.
- **Emitting all helpers.** Every native backend calls all seven platform emitters. A new platform must define all labels, even when most are stubs returning -1.
- **Forgetting stack alignment.** The current frame convention assumes 16-byte alignment; a new ABI may require 8 or 4.
- **Mixing host and target endianness.** The compiler's own ``long long`` layout is not the target's memory order.
- **Using ``system()`` unquoted.** Paths with spaces break the link step today; a port should use an argv-based spawn or quote carefully.
- **Changing the analyzer for one backend.** Keep semantic checks shared so all targets reject the same programs.
- **Forgetting the bytecode tests.** The VM should remain independent of native codegen; run its tests after every front-end change.

.. _11-suggested-order-of-work-completed-for-the-current-targets:

11. Suggested order of work (completed for the current targets)
---------------------------------------------------------------

1. **Freestanding x86-64**: keep the existing codegen, replace the platform layer with a halt loop and a static arena. This validates the boundary without touching instruction selection.
2. **x86-32**: adapt the existing codegen to 32-bit registers and ``int 0x80``; reuse most of the instruction selection.
3. **x86-16**: write a new backend with a 16-bit value model and flat-binary output.
4. **ARM32 / RISC-V**: write new backends; do not try to share x86 instruction selection.
5. **VM**: keep the bytecode backend architecture-neutral and use it as a cross-check for front-end behavior.

Steps 1–4 are implemented and covered by ``make test-cross``. The freestanding layer uses port 0xE9 for output; x86-16 maps ``sys_write`` to BIOS ``int 10h``; ARM32 uses PL011 UART0; RISC-V uses the NS16550. Each step ends with a compiling, running ``.ess`` example: ``examples/boot_ibm_pc.ess``, ``examples/bare_arm32.ess``, and ``examples/bare_riscv64.ess``.

.. _12-next:

12. Next
--------

Return to the documentation index at `README.md <README.rst>`_, or review the language reference in `03-SYNTAX-AND-TYPES.md <03-SYNTAX-AND-TYPES.rst>`_. To add another target, extend ``src/target.c``, add a ``codegen_<arch>.c/.h``, add a ``platform_<target>.c``, wire a new ``EssTargetId`` into ``src/platform.c``, and add a verification target to the Makefile.

.. _02-getting-started:

====================
02 — Getting Started
====================

This chapter builds the toolchain, compiles a program, runs it, and shows the commands used by the test suite.

.. _1-requirements:

1. Requirements
---------------

E// targets **Linux x86-64** with the current native backend. You need:

+-----------------------------------+------------------------------------+
| Tool                              | Purpose                            |
+===================================+====================================+
| ``gcc`` (or another C99 compiler) | builds the E//C compiler and VM    |
+-----------------------------------+------------------------------------+
| ``nasm``                          | assembles generated ``.asm`` files |
+-----------------------------------+------------------------------------+
| ``ld`` (GNU binutils)             | links the ELF64 executable         |
+-----------------------------------+------------------------------------+
| ``make``                          | convenience targets                |
+-----------------------------------+------------------------------------+
| ``python3``                       | only for the TCP integration test  |
+-----------------------------------+------------------------------------+

The C sources are strict C99 (``-std=c99 -Wall -Wextra -pedantic``) and use no external libraries. The generated programs use Linux syscalls directly.

Check the tools:

.. code-block:: console

   $ gcc --version | head -1
   $ nasm -v
   $ ld --version | head -1

.. _2-build-the-toolchain:

2. Build the toolchain
----------------------

From the repository root:

.. code-block:: console

   $ make

This produces:

- ``./essc`` — the compiler
- ``./essvm`` — the bytecode interpreter

To remove build products:

.. code-block:: console

   $ make clean

``make all`` builds both binaries without running tests.

.. _3-your-first-program:

3. Your first program
---------------------

Create ``hello.ess`` (the repository already has ``examples/hello.ess``):

.. code-block:: text

   fn main() -> u64 {
       let msg: ptr<u8> = "Hello World!\n";
       let len: u64 = 13;
       sys_write(1, msg, len);
       ret 0;
   }

Compile and run:

.. code-block:: console

   $ ./essc hello.ess -o build/hello
   $ ./build/hello
   Hello World!
   $ echo $?
   0

``main`` returns a ``u64``. The generated ``_start`` moves that value into ``rdi`` and calls ``ess_exit``, which invokes ``exit_group``.

.. _what-gets-generated:

What gets generated
~~~~~~~~~~~~~~~~~~~

.. code-block:: console

   $ ./essc examples/hello.ess -o build/hello --emit-asm
   $ sed -n '/^main:/,/^ess_exit:/p' build/hello.asm

.. code-block:: nasm

   main:
       push rbp
       mov rbp, rsp
       sub rsp, 16
       lea rax, [rel str_0]
       mov [rbp-8], rax
       mov rax, 13
       mov [rbp-16], rax
       mov rdi, 1
       mov rsi, [rbp-8]
       mov rdx, [rbp-16]
       call ess_sys_write
       mov rax, 0
       mov rsp, rbp
       pop rbp
       ret

The string is emitted into ``.rodata`` with a trailing NUL:

.. code-block:: nasm

   section .rodata
   str_0: db 0x48, 0x65, 0x6C, 0x6C, 0x6F, 0x20, 0x57, 0x6F, 0x72, 0x6C, 0x64, 0x21, 0x0A, 0x00

The extra NUL is deliberate: builtins such as ``sys_open`` and ``sys_run`` expect C-style paths/commands.

.. _4-cli-reference:

4. CLI reference
----------------

.. code-block:: text

   usage: essc <input.ess> [-o output] [--target=<name>] [--endian=little|big] [--org=addr] [--boot] [--linker=builtin|zig|ld] [-l<lib>] [-L<path>] [--emit-asm | --emit-bytecode | --vm] [-nn | --no-nasm] [-dr | --direct-run [-- args...]]
          essc build [-f build.ess]

Examples:

.. code-block:: console

   $ ./essc examples/hello.ess -o build/hello
   $ ./essc examples/hello.ess --emit-asm -o build/hello       # keep build/hello.asm
   $ ./essc examples/vm_test.ess --emit-bytecode -o build/vm_test.essb
   $ ./essvm build/vm_test.essb
   $ ./essc examples/vm_test.ess --vm                         # compile and run in-process
   $ ./essc --endian=big examples/endian_test.ess -o build/endian_test_be
   $ ./essc --endian big examples/endian_test.ess -o build/endian_test_be
   $ ./essc --target=x86_32 examples/hello.ess -o build/hello32
   $ ./essc --target=x86_16 --boot examples/boot_ibm_pc.ess -o build/boot.bin
   $ ./essc --target=arm32 examples/bare_arm32.ess -o build/bare_arm32
   $ ./essc --target=riscv64 examples/bare_riscv64.ess -o build/bare_riscv64
   $ ./essc examples/hello.ess -lSDL2 -o build/sdl_app
   $ ./essc examples/hello.ess -Lbuild -lhelper -o build/app
   $ ./essc -nn examples/hello.ess -o build/hello_nn   # no nasm, no ld
   $ ./essc -nn --target=win64 examples/hello.ess -o build/hello_nn.exe
   $ ./essc -dr examples/hello.ess                      # compile + run in RAM, no output file
   $ ./essc -dr examples/cli_wordcount.ess 'the quick brown fox'
   $ ./essc -dr -- examples/cli_wordcount.ess 'the quick brown fox'
   $ ./essc build -f demos/project_demo/build.ess

Rules:

- The input **must** end in ``.ess``.
- Without ``-o``, the output is the input path without the extension. With ``--emit-bytecode``, the default extension is ``.essb``.
- Missing parent directories of the ``-o`` path are created automatically, so ``-o build/sub/prog`` works on its own. ``-dr`` never writes to disk and is unaffected.
- ``--emit-asm`` still links a native executable; it just does not delete ``<output>.asm``.
- If assembly or linking fails, ``essc`` keeps the ``.asm`` file and prints its path for debugging.
- ``--target`` selects a native backend (``x86_64-linux``, ``x86_64-freestanding``, ``x86_32``, ``x86_16``, ``arm32``, ``riscv64``, ``win32``, ``win64``, ``mips32``, ``mips64``, ``ppc32``, ``ppc64``). Bytecode modes ignore it. See `12-PORTING-GUIDE.md <12-PORTING-GUIDE.rst>`_.
- ``--org`` and ``--boot`` configure the x86-16 flat binary; ``--boot`` pads to 512 bytes with the ``55 AA`` signature.
- ``--vm`` and ``--emit-bytecode`` use the portable backend, which supports a smaller language subset. See `11-EVM-BYTECODE.md <11-EVM-BYTECODE.rst>`_.
- ``--endian`` affects unannotated multi-byte types. Explicit ``be_*``/``le_*`` types and ``@endian`` bitstructs keep their declared order. See `07-ENDIANNESS.md <07-ENDIANNESS.rst>`_.
- ``-l<lib>`` and ``-L<path>`` add libraries and search directories to the native link step. ELF targets also get the platform dynamic loader.
- ``-nn`` / ``--no-nasm`` is **experimental**: it encodes x86-64 machine code in-process and writes the executable directly (ELF64 for ``x86_64-linux``, PE32+ with a kernel32 import table for ``win64``), invoking neither ``nasm`` nor ``ld``. Other targets are rejected with a one-line error.
- ``-dr`` / ``--direct-run`` compiles and executes a program without leaving
  compiled files on disk. On Linux ``x86_64-linux`` it builds the ELF64 image in
  memory and executes it from an anonymous ``memfd`` (via ``/proc/self/fd``); on
  Windows hosts ``win64`` builds PE32+ in memory and runs a self-deleting
  temporary executable, while ``win32`` uses the self-deleting assembler/linker
  path. If the in-process encoder cannot cover a construct, direct-run falls back
  to a self-deleting assembler/linker temporary build. Everything after the input
  ``.ess`` file is forwarded to the program starting at ``argv(1)`` — including
  flags, so ``essc -dr prog.ess --help`` reaches the program — while ``argv(0)``
  is the input path and a ``--`` directly after the input is dropped as a
  separator. ``essc`` exits with the program's exact status. ``-dr`` cannot be
  combined with ``-o``, ``--emit-asm``, ``--emit-bytecode``, or ``--vm`` when
  those come before the input, and non-host targets are rejected with a one-line
  error. A ``#!...`` shebang on line 1 is skipped, so
  ``#!/usr/bin/env -S essc -dr`` scripts work and keep their line numbers in
  diagnostics. The ``memfd`` path needs no temporary directory at all; the
  fallback build lives in ``$TMPDIR`` and is removed on completion and on
  ``SIGINT``/``SIGTERM``/``SIGHUP``/``SIGQUIT``.

.. _5-run-the-test-suite:

5. Run the test suite
---------------------

.. code-block:: console

   $ make test

This target:

1. builds the compiler and VM,
2. runs the self-hosting bootstrap,
3. compiles and runs the core language examples,
4. runs the no-NASM and direct-run checks (in-RAM execution, argv and flag
   forwarding, exit status, shebang line numbers, temporary-file cleanup, and
   the assembler/linker fallback),
5. checks that negative tests fail with the expected one-line diagnostics.

Expected tail:

.. code-block:: text

   Bootstrap passed: E// compiled E//, independent of C
   Hello test passed: 'Hello World!', exit 0
   Lexical scope test passed: lexical scopes + arenas, exit 0
   Move test passed: move accepted, exit 0
   Ownership check: use-after-move rejected
   Ownership check: double move rejected
   Ownership check: out-of-scope arena pointer rejected
   Ownership example rejected: fail_move.ess (one line)
   Ownership example rejected: fail_scope.ess (one line)
   Hardware test passed: registers, bitstructs, raw opcodes, inline asm, exit 0
   Direct-run test passed: hello (@low syscalls, no output file)
   Direct-run test passed: argv forwarding (@high sessions)
   Bytecode test passed: essc --vm ran bytecode, exit 0
   Bytecode test passed: essvm ran saved bytecode, exit 0

Then the advanced suite:

.. code-block:: console

   $ make test-advanced

Expected tail:

.. code-block:: text

   Advanced examples built: elf_reader, net_echo, fib_bench, endian_test
   Advanced test passed: be/le types, @endian bitstructs, little default
   Advanced test passed: --endian=big changes default memory order
   Advanced test passed: VM and essvm honor be/le pointer byte order
   Advanced test passed: ELF64 magic + entry point parsed
   Advanced test passed: fib(60) benchmark
   Advanced test passed: TCP echo, 2 connections, per-connection arena

.. _individual-targets:

Individual targets
~~~~~~~~~~~~~~~~~~

+------------------------+---------------------------------------------------------------------------+
| Target                 | What it does                                                              |
+========================+===========================================================================+
| ``make bootstrap``     | Builds stage 1, stage 2, and ``hello_self``; verifies output.             |
+------------------------+---------------------------------------------------------------------------+
| ``make advanced``      | Compiles ``elf_reader``, ``net_echo``, ``fib_bench``, ``endian_test``.    |
+------------------------+---------------------------------------------------------------------------+
| ``make test-endian``   | Runs native and ``--endian=big`` endian tests plus VM byte-order checks.  |
+------------------------+---------------------------------------------------------------------------+
| ``make test-advanced`` | Runs ``advanced``, ``test-endian``, ELF parsing, benchmark, and TCP echo. |
+------------------------+---------------------------------------------------------------------------+
| ``make test-lib``      | Runs the bundled ``lib/hash.ess`` and ``lib/crypto.ess`` vectors.         |
+------------------------+---------------------------------------------------------------------------+

.. _6-a-tour-of-the-examples:

6. A tour of the examples
-------------------------

+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| Program                | Command                                                                                  | What to look for                     |
+========================+==========================================================================================+======================================+
| ``hello.ess``          | ``./essc examples/hello.ess -o build/hello && ./build/hello``                            | string literal + ``sys_write``       |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| ``arena_test.ess``     | ``./essc examples/arena_test.ess -o build/arena_test && ./build/arena_test``             | nested scopes, shadowing, two arenas |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| ``ownership_test.ess`` | ``./essc examples/ownership_test.ess -o build/ownership_test && ./build/ownership_test`` | accepted ``move``                    |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| ``hw_test.ess``        | ``./essc examples/hw_test.ess -o build/hw_test && ./build/hw_test \| od -An -tx1``       | exact bytes ``0a 03 6f 6b 0a``       |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| ``vm_test.ess``        | ``./essc examples/vm_test.ess --vm``                                                     | ``VM OK`` / ``*VM OK``               |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| ``elf_reader.ess``     | ``./build/elf_reader build/hello``                                                       | ELF magic and entry point            |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| ``endian_test.ess``    | ``./build/endian_test``                                                                  | every byte-order mode                |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| ``fib_bench.ess``      | ``./build/fib_bench``                                                                    | ``fib(60)`` and ``rdtsc`` cycles     |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+
| ``net_echo.ess``       | ``./build/net_echo 18080 1``                                                             | TCP echo server                      |
+------------------------+------------------------------------------------------------------------------------------+--------------------------------------+

The hardware example writes raw bytes before the text:

.. code-block:: console

   $ ./build/hw_test | od -An -tx1
    0a 03 6f 6b 0a

``0a 03`` is the packed ``Flags`` bitstruct (``low = 0b1010``, pad, ``high = 0b11``), followed by ``ok\n``.

.. _7-troubleshooting:

7. Troubleshooting
------------------

.. _essc-nasm-ld-failed:

``essc: nasm/ld failed``
~~~~~~~~~~~~~~~~~~~~~~~~

The generated assembly is kept next to the output. Inspect it:

.. code-block:: console

   $ ./essc examples/hello.ess -o build/hello
   essc: nasm/ld failed (status 256)
   essc: generated assembly kept at 'build/hello.asm' for debugging
   $ nasm -f elf64 build/hello.asm -o build/hello.o

Common causes are an unknown identifier in ``asm { ... }``, a register name the backend does not know, or a missing ``nasm``.

.. _essc-input-must-be-a-ess-file:

``essc: input must be a .ess file``
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The compiler intentionally requires the ``.ess`` extension. Rename the source or pass a ``.ess`` path.

.. _essc-line-n-alloc-outside-arena:

``essc: ...: line N: alloc outside arena``
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``alloc(n)`` is only legal inside an ``arena N { ... }`` block. See `04-MEMORY-AND-ARENAS.md <04-MEMORY-AND-ARENAS.rst>`_.

.. _essc-line-n-use-of-moved-x:

``essc: ...: line N: use of moved 'x'``
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The value was passed to ``move`` and then used again. Reorder the code or move the value once, at the end of its useful life. See `05-OWNERSHIP-SYSTEM.md <05-OWNERSHIP-SYSTEM.rst>`_.

.. _essc-line-n-arena-pointer-p-out-of-scope:

``essc: ...: line N: arena pointer 'p' out of scope``
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

An arena-backed pointer escaped its arena block. Keep the pointer's use inside the arena, or copy the data into an outer arena/stack value. See `04-MEMORY-AND-ARENAS.md <04-MEMORY-AND-ARENAS.rst>`_.

.. _essc-bytecode-control-flow-not-supported:

``essc: bytecode: control flow not supported``
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``--vm`` and ``--emit-bytecode`` use the portable backend, which currently supports straight-line code only. Compile natively, or restructure the program. See `11-EVM-BYTECODE.md <11-EVM-BYTECODE.rst>`_.

.. _tcp-test-fails-with-address-already-in-use:

TCP test fails with “Address already in use”
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The test uses port ``18471`` and sets ``SO_REUSEADDR``. If a previous run is still alive, stop it:

.. code-block:: console

   $ pkill net_echo
   $ make test-advanced

.. _running-on-a-non-x86-64-host:

Running on a non-x86-64 host
~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The native backend emits x86-64 ELF only. The VM (``essvm``) is C99 and can be built elsewhere, but the current bytecode subset is limited. See `12-PORTING-GUIDE.md <12-PORTING-GUIDE.rst>`_.

.. _8-next-steps:

8. Next steps
-------------

- Learn the complete language surface: `03-SYNTAX-AND-TYPES.md <03-SYNTAX-AND-TYPES.rst>`_.
- Understand the arena model and its generated assembly: `04-MEMORY-AND-ARENAS.md <04-MEMORY-AND-ARENAS.rst>`_.
- Move on to ownership: `05-OWNERSHIP-SYSTEM.md <05-OWNERSHIP-SYSTEM.rst>`_.

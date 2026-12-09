.. _10-self-hosting:

=================
10 — Self-Hosting
=================

E// has a working bootstrap chain. It does **not** yet have a full self-hosted compiler. This chapter explains exactly what the chain proves, how each stage works, and where the boundary is.

.. _1-the-three-compilers:

1. The three compilers
----------------------

+-----------------+-----------------------------------+----------------------------------+--------------------------------------------------------------------------------+
| Binary          | Built from                        | Written in                       | What it does                                                                   |
+=================+===================================+==================================+================================================================================+
| ``essc``        | ``src/*.c``                       | C99                              | Full reference compiler: lexer, parser, analyzer, x86-64 and bytecode backends |
+-----------------+-----------------------------------+----------------------------------+--------------------------------------------------------------------------------+
| ``essc_stage1`` | ``src_ess/essc.ess``              | E//                              | Emits the embedded stage2 source, assembles and links it                       |
+-----------------+-----------------------------------+----------------------------------+--------------------------------------------------------------------------------+
| ``essc_stage2`` | emitted by stage1                 | NASM (embedded as an E// string) | Tiny compiler: extracts one string literal and emits a printer                 |
+-----------------+-----------------------------------+----------------------------------+--------------------------------------------------------------------------------+
| ``hello_self``  | ``examples/hello.ess`` via stage2 | generated NASM                   | Prints ``Hello World!``                                                        |
+-----------------+-----------------------------------+----------------------------------+--------------------------------------------------------------------------------+

The chain is:

.. code-block:: text

   src_ess/essc.ess ──[ C essc ]──> build/essc_stage1 ──> build/essc_stage2
                                                             │
   examples/hello.ess ───────────────────────────────────────┘
                                                             ▼
                                                      build/hello_self

Commands:

.. code-block:: console

   $ make bootstrap
   $ ./essc src_ess/essc.ess -o build/essc_stage1
   $ ./build/essc_stage1 src_ess/essc.ess -o build/essc_stage2
   $ ./build/essc_stage2 examples/hello.ess -o build/hello_self
   $ ./build/hello_self
   Hello World!

``make bootstrap`` performs all of the above and asserts the output:

.. code-block:: text

   Bootstrap passed: E// compiled E//, independent of C

.. _2-stage-1:

2. Stage 1
----------

``src_ess/essc.ess`` is a 127-line E// program. It uses only features the reference compiler already supports:

- ``main``, ``argc()``, ``argv(n)``
- ``arena`` and ``alloc``
- ``ptr<u8>`` and byte-indexed loads/stores
- ``if``, ``while``, comparisons
- ``sys_open``, ``sys_read``, ``sys_write``, ``sys_close``, ``sys_run``
- string literals

Its structure:

.. code-block:: text

   fn main() -> u64 {
       let count: u64 = argc();
       if (count != 4) {
           sys_write(2, "usage: essc <input.ess> -o <output>\n", 36);
           ret 1;
       }

       arena 1048576 {
           let inpath: ptr<u8> = argv(1);
           let outpath: ptr<u8> = argv(3);
           let src: ptr<u8> = alloc(1024);
           let asmb: ptr<u8> = alloc(16384);
           let cmdb: ptr<u8> = alloc(16384);
           let stage2: ptr<u8> = "; Stage 2 compiler, ...";
           ...
       }
   }

The ``stage2`` string is a **complete NASM program stored as a string literal**. Stage1:

1. Checks for exactly four arguments. It does not verify that ``argv[2]`` is literally ``-o``.
2. Opens ``argv[1]``, reads up to 1024 bytes into ``src``, closes it. The read is only a liveness check; stage1 does not use the source contents.
3. Copies the embedded stage2 string into ``asmb``.
4. Copies ``argv[3] + ".asm"`` into ``cmdb``, opens it with flags ``577`` (``O_WRONLY | O_CREAT | O_TRUNC``), writes the stage2 assembly, and closes it.
5. Builds the command ``nasm -f elf64 <out>.asm -o <out>.o && ld <out>.o -o <out>`` in ``cmdb``.
6. Runs the command with ``sys_run`` and checks the status.

Because the embedded text is a fixed assembly program, stage1 behaves the same for every input file. Its role is to be a non-trivial E// program that the C compiler can compile and that a generated native binary can execute. It exercises file I/O, string copying, pointer indexing, loops, and process spawning.

Stage1 is 18,696 bytes on the reference build.

.. _3-stage-2:

3. Stage 2
----------

Stage2 is emitted from the embedded NASM string, not from the ``.ess`` source. It is a freestanding static ELF and shares no code with ``src/``.

.. code-block:: console

   $ file build/essc_stage2
   build/essc_stage2: ELF 64-bit LSB executable, x86-64, version 1 (SYSV),
   statically linked, not stripped
   $ ls -l build/essc_stage2
   -rwxr-xr-x 1 andres andres 11920 ... build/essc_stage2

Stage2's actual algorithm:

1. Require ``argc == 4``. Otherwise print ``usage: essc <input.ess> -o <output>`` and exit 1.
2. Open ``argv[1]`` and read up to 65,536 bytes into a static buffer. Close the file. An open failure exits 2.
3. Scan the buffer for the first ``"`` byte. If none is found, print ``essc: no string literal`` and exit 4.
4. Copy bytes until the next ``"`` or end of buffer. Decode ``\n``, ``\t``, ``\r``, and ``\0``; any other escaped character is copied literally.
5. Emit:

   .. code-block:: nasm

      section .rodata
      str_0: db 0x..., 0x...
      section .text
      global _start
      _start:
          call main
          mov rdi, rax
          mov eax, 60
          syscall
      main:
          push rbp
          mov rbp, rsp
          sub rsp, 16
          lea rax, [rel str_0]
          mov [rbp-8], rax
          mov rax, <length>
          mov [rbp-16], rax
          mov rdi, 1
          mov rsi, [rbp-8]
          mov rdx, [rbp-16]
          mov eax, 1
          syscall
          mov rax, 0
          mov rsp, rbp
          pop rbp
          ret

6. Write the assembly to ``argv[3] + ".asm"``, then run ``nasm`` and ``ld``. Write failure exits 5; assembler/linker failure exits 6.

This is a string-extracting compiler, not a general E// compiler. It has no lexer, parser, analyzer, or code generator for language constructs. It treats the first quoted string in the file as the entire program.

Verified behavior:

.. code-block:: console

   $ ./build/essc_stage2 /tmp/self1.ess -o /tmp/self1 && /tmp/self1
   Custom!

   $ ./build/essc_stage2 /tmp/two.ess -o /tmp/two && /tmp/two
   first

   $ ./build/essc_stage2 /tmp/nostr.ess -o /tmp/nostr
   essc: no string literal
   $ echo $?
   4

   $ ./build/essc_stage2 /tmp/nostr.ess -o
   usage: essc <input.ess> -o <output>
   $ echo $?
   1

The ``two.ess`` test contains ``"first\n"`` and ``"second\n"``. Stage2 extracts only the first string, so the generated program prints ``first``.

``examples/hello.ess`` contains the first string ``"Hello World!\n"`` and stage2 emits a program that prints it. That is what ``make bootstrap`` checks.

.. _4-what-the-bootstrap-proves:

4. What the bootstrap proves
----------------------------

The chain verifies several concrete properties:

- The C compiler can compile a real, non-trivial E// program (``src_ess/essc.ess``) that uses arenas, pointers, loops, file I/O, and process spawning.
- The resulting stage1 binary runs without libc or a C runtime. It uses only the helpers emitted by the platform layer.
- Stage1 can emit a complete NASM program and drive ``nasm``/``ld`` through ``sys_run``.
- The generated stage2 binary is an independent static ELF that compiles a source file and produces a working executable.
- The resulting ``hello_self`` binary prints the expected output and exits 0.

That is a real bootstrap path: a compiler written in E// produces a binary that compiles E// source, albeit only the string-literal subset.

.. _5-what-it-does-not-prove:

5. What it does not prove
-------------------------

The chain is often described as “E// compiled E//”. Read carefully: the **driver** is written in E//, but the compiler embedded in stage1 is NASM, and stage2 is not written in E//. The parts that matter for full self-hosting are still C.

Specifically:

- **Stage2 cannot compile itself.** Running it on ``src_ess/essc.ess`` would extract the first string from that file (the embedded stage2 source) and emit a program that prints the assembly text. It would not produce a compiler.
- **Stage2 has no language front end.** It does not tokenize, parse, check names, or generate code for declarations, control flow, or syscalls. It only finds a quote.
- **Stage2 supports one string.** Multiple literals, escapes beyond ``n/t/r/0``, and all non-string constructs are ignored.
- **Input is capped at 64 KiB.** A larger source is truncated before scanning.
- **Paths are not quoted.** Stage1 and stage2 concatenate ``argv`` values directly into ``nasm``/``ld`` command lines. Paths with spaces or shell metacharacters fail or change meaning.
- **No Advanced features.** The self-hosted path has no ``be_*``/``le_*``, ``@endian``, ``--endian``, ``bitstruct``, or ``bitpack`` support. Those live in the C reference compiler.
- **No ``--emit-asm``, ``--vm``, or ``--endian`` flags.** Stage2 accepts only the four-argument shape and ignores ``argv[2]``.

The reference compiler is still the only way to compile the full language.

.. _6-why-full-self-hosting-is-blocked:

6. Why full self-hosting is blocked
-----------------------------------

Writing the full compiler in E// is not just a matter of porting code. The current language lacks the features a compiler implementation needs:

- **No user function parameters or calls.** The analyzer rejects parameters, and only ``main`` is invoked. A compiler needs many functions with arguments and return values.
- **No general structs or arrays.** Bitstructs pack integers; they are not addressable records. The AST, token list, and symbol table would need arrays of structures.
- **No heap beyond arenas with a fixed capacity.** A compiler needs growable token and AST storage; arenas can only bump-allocate and cannot reallocate.
- **No globals or modules.** All state must be threaded through locals in a single function or duplicated per function.
- **No unary operators, ``for``, ``break``, or ``continue``.** These are conveniences, but their absence makes large state machines awkward.
- **No ``malloc``/``realloc``.** ``src/`` relies on ``ess_malloc``/``ess_realloc``; the E// runtime has only arena bump allocation.
- **No string comparison or formatting.** Diagnostics and code emission would need hand-written loops, which is possible but verbose.

A full self-host would require extending the language first, then writing the compiler in E// and reaching a fixed point (``stage2`` compiles ``essc.ess`` to an identical-behaving ``stage3``). The current chain is a deliberate bootstrap milestone, not that fixed point.

.. _7-extending-the-bootstrap:

7. Extending the bootstrap
--------------------------

The practical path is incremental:

1. **Grow the language** until the compiler's data structures can be expressed: parameters, calls, structs, arrays, growable allocation.
2. **Port the front end first.** A lexer and parser in E// can be tested by printing token and AST summaries.
3. **Port the analyzer.** Name resolution, slots, moves, and arena expiry are the semantic core.
4. **Port the x86-64 backend.** It emits text; string building and integer formatting are the main work.
5. **Replace the embedded NASM string** in ``src_ess/essc.ess`` with the real compiler once it can compile itself.
6. **Verify a fixed point.** Compile the E// compiler with stage1, use that stage2 to compile the compiler again, and compare behavior (and ideally bytes) across stages.

Until then, keep the C bootstrap as the reference implementation and the source of truth for language behavior. The documentation in this repository describes that implementation.

.. _8-build-details:

8. Build details
----------------

``make bootstrap`` depends on ``essc`` and writes into ``build/``:

.. code-block:: make

   bootstrap: $(TARGET)
   	@mkdir -p $(BUILD_DIR)
   	@./$(TARGET) src_ess/essc.ess -o $(BUILD_DIR)/essc_stage1
   	@./$(BUILD_DIR)/essc_stage1 src_ess/essc.ess -o $(BUILD_DIR)/essc_stage2
   	@./$(BUILD_DIR)/essc_stage2 examples/hello.ess -o $(BUILD_DIR)/hello_self
   	@output="$$($(BUILD_DIR)/hello_self)" && \
   	  test "$$output" = "Hello World!" && \
   	  echo "Bootstrap passed: E// compiled E//, independent of C"

Reference sizes on the current build:

+-----------------------+--------------+
| Binary                | Size         |
+=======================+==============+
| ``build/essc_stage1`` | 18,696 bytes |
+-----------------------+--------------+
| ``build/essc_stage2`` | 11,920 bytes |
+-----------------------+--------------+
| ``build/hello_self``  | 8,888 bytes  |
+-----------------------+--------------+

Sizes vary with the linker and exact environment; the important check is that ``hello_self`` prints ``Hello World!`` and exits 0.

.. _9-next:

9. Next
-------

The bytecode format and VM are documented in `11-EVM-BYTECODE.md <11-EVM-BYTECODE.rst>`_.

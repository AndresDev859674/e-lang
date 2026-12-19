.. _01-philosophy:

===============
01 — Philosophy
===============

E// is a universal, general-purpose programming language for people who want the machine to stay visible—and a direct answer to C++, Rust, and the bloat of modern programming languages.

It is for everyday software—CLI tools, backend services, parsers, algorithms, games, and user-space apps—and for kernels, drivers, and boot sectors. The two worlds share one language: ``@high`` sessions give ordinary programs strings and vectors, while ``@low`` keeps raw registers, bit-exact layouts, exact opcodes, and byte order available as a permanent pillar rather than an escape hatch. E// refuses to trade compile speed, simplicity, or hardware transparency for convenience. It is a small language built around a small toolchain, with a memory model that can be explained on one page and output that can be read without a decompiler. The file extension is ``.ess``.

.. _1-absolute-lightweight-design-an-answer-to-c-and-rust:

1. Absolute lightweight design: an answer to C++ and Rust
---------------------------------------------------------

Modern languages ask users to pay for complexity they did not choose. C++ offers power wrapped in endless rules, implicit costs, header and template machinery, and manual memory management that leaks by default. Rust removes some of those hazards with a heavyweight borrow checker, lifetime annotations, and a Cargo-centered ecosystem, but the compiler, build system, and cognitive tax are themselves a kind of bloat.

E// is built on the opposite bet: **absolute lightweight design and zero bloat**.

- **Millisecond compilation.** A tiny strict-C99 toolchain lexes, parses, analyzes, and emits assembly in milliseconds, without a whole-program solver or an optimization pipeline that hides memory traffic.
- **Zero-GC deterministic memory safety.** Arenas, Memory Sessions, and simple explicit ownership replace both C++'s manual ``new``/``delete`` and Rust's borrow inference. There is no garbage collector, no reference counting, and no lifetime inference.
- **Explicit hybrid control.** ``@low`` gives cycle-accurate hardware access; ``@high`` gives modern ergonomics. Both live in one language with no invisible barriers between them.
- **No heavyweight ecosystem.** One command compiles a program: no manifests, no dependency resolver, no build graph.

Running on constrained hardware such as a 16-bit IBM PC with 640KB RAM is one concrete demonstration of how little weight the toolchain carries—not the definition of the language. The same pipeline builds a word-count CLI, a config parser, a sort/search program, and a boot sector.

That design choice produces concrete constraints:

- **Single-pass style compilation.** Lexing, parsing, analysis, and code generation are separate simple stages over an in-memory AST. There is no optimization pipeline, no intermediate representation graph, and no whole-program solver.
- **Textual output.** The native backend writes NASM assembly. ``nasm`` assembles it, ``ld`` links it. You can inspect the entire program between compilation and execution.
- **No runtime.** The generated binary starts at ``_start``, calls ``main``, and exits through ``exit_group``. There is no libc, no startup object, no dynamic loader dependency, and no allocator unless you ask for an arena.
- **Small artifacts.** On the current tree:

+-----------------------------+----------------+
| Artifact                    | Size           |
+=============================+================+
| ``essc`` (all six backends) | ~240,000 bytes |
+-----------------------------+----------------+
| ``essvm``                   | 25,800 bytes   |
+-----------------------------+----------------+
| self-hosted stage 2         | 11,920 bytes   |
+-----------------------------+----------------+
| ``hello`` native binary     | 9,744 bytes    |
+-----------------------------+----------------+
| ``hello`` bytecode          | 342 bytes      |
+-----------------------------+----------------+

- **Fast feedback.** A full ``hello`` compile, including ``nasm`` and ``ld``, takes roughly 12.6–13.3 ms on the development machine. The frontend alone (``--emit-bytecode``) takes roughly 1.0–1.5 ms.

These numbers are measurements, not slogans. They will vary with the host, but they explain the shape of the design: every stage is small enough to keep in your head.

.. _2-zero-bloat-and-deterministic-memory-safety:

2. Zero bloat and deterministic memory safety
---------------------------------------------

A language can be small in syntax and still be enormous in behaviour. C++ hides cost behind constructors, templates, and implicit conversions; Rust hides it behind borrow inference and monomorphized generics. E// avoids both by making the runtime explicit:

.. code-block:: text

   fn main() -> u64 {
       arena 4096 {
           let buf: ptr<u8> = alloc(16);
           buf[0] = 0xFF;
       } // munmap(base, 4096) is emitted here
       ret 0;
   }

There is no garbage collector deciding when to pause, no finalizer, no hidden reference count, and no borrow checker analyzing aliases. An arena is a region. ``alloc`` bumps an offset. The closing brace calls ``ess_arena_destroy``, which invokes ``munmap``. If the bump would exceed the region, the generated code jumps to ``ess_arena_overflow``, which exits with status 1. That is deterministic memory safety with a cost model a programmer can read directly from the generated assembly.

The same philosophy applies to expressions. The code generator does not silently introduce runtime helpers for arithmetic. A two-operand add becomes:

.. code-block:: nasm

   mov rax, rbx
   push rax
   mov rax, 1
   mov r11, rax
   pop rax
   add rax, r11
   mov rbx, rax

This is not the shortest possible instruction sequence. It is a direct, predictable sequence with a visible stack discipline. The goal is inspectability first, and instruction count second.

.. _3-pragmatic-non-annoying-diagnostics:

3. Pragmatic, non-annoying diagnostics
--------------------------------------

E// deliberately does **not** error on:

- unused variables,
- implicit integer widening or narrowing,
- raw address assignments such as ``let vga: ptr<u16> = 0xB8000;``,
- assigning a ``u64`` where a ``u32`` was declared,
- using a register-bound variable in ordinary expressions,
- inline assembly that the language cannot type-check.

The compiler **does** stop compilation on violations that would otherwise produce undefined behaviour at the language level:

- use after ``move``,
- moving the same value twice,
- using an arena pointer after its arena scope has closed,
- calling ``alloc`` outside an arena,
- malformed byte literals, unknown registers, unknown struct names, or wrong builtin arity.

Diagnostics are short and one line:

.. code-block:: console

   $ ./essc examples/fail_move.ess -o build/fail_move
   essc: examples/fail_move.ess: line 6: use of moved 'buf'
   $ ./essc examples/fail_scope.ess -o build/fail_scope
   essc: examples/fail_scope.ess: line 6: arena pointer 'p' out of scope

This is the anti-Cargo stance: the compiler is a tool, not a supervisor. A borrow checker and a package manager solve real problems, but they also turn writing a small program into a negotiation with the toolchain. E// trusts the programmer with the machine and enforces only the invariants the language actually promises. The result is a compiler that starts instantly, builds in milliseconds, and never inserts a hidden runtime barrier between you and the code.

.. _4-memory-is-deterministic-by-construction:

4. Memory is deterministic by construction
------------------------------------------

E// has three storage classes, and all three are visible:

+------------------+---------------------+------------------------------------------------+
| Storage          | Lifetime            | Release                                        |
+==================+=====================+================================================+
| Stack slots      | lexical scope       | ``add rsp, N`` at scope exit                   |
+------------------+---------------------+------------------------------------------------+
| Register binding | lexical scope       | no stack slot; the physical register is reused |
+------------------+---------------------+------------------------------------------------+
| Arena region     | lexical arena scope | ``munmap(base, capacity)`` at scope exit       |
+------------------+---------------------+------------------------------------------------+

A pointer allocated from an arena is tracked by the analyzer with the arena's identity. Once the arena scope closes, the name is marked expired and any later reference is an error. This is not a full lifetime type system; it is a direct check for the most common escape—the same class of bug C++ leaves to discipline and Rust attacks with inference. E// chooses an explicit, inspectable rule instead of either.

``move`` is deliberately narrow. It marks a symbol moved and rejects later references. It does not attempt alias analysis, borrow inference, or copy elision. ``send_buffer`` is the ownership sink used by the tests; it emits no machine code. The goal is to make ownership transfer explicit where the programmer writes it, not to infer an ownership graph.

.. _5-hardware-is-part-of-the-language:

5. Hardware is part of the language
-----------------------------------

Most general-purpose languages treat byte order, exact instruction bytes, and registers as library or compiler details, available only by leaving the language. E// exposes them through its ``@low`` half, so explicit hybrid control is part of the design rather than an add-on:

.. code-block:: text

   @endian(big)
   bitstruct NetHeader {
       src_port: u16;
       dst_port: u16;
       length: u32;
   }

   fn hardware_ops() -> u64 {
       reg rbx counter: u64 = 0;
       counter = counter + 1;

       let port: ptr<be_u16> = 0x4000;
       port[0] = 8080;

       raw {
           0b10010000,   // NOP
           0xCC          // INT3
       }

       asm {
           "cli"
           "hlt"
       }
       ret 0;
   }

Bit order is defined: in a big-endian bitstruct, the first field occupies the most significant bits; in a little-endian bitstruct, it occupies the least significant bits. Padding fields are zero-filled. Packing is pure integer shifting and masking, visible in the generated assembly.

The example above is illustrative: ``cli`` and ``hlt`` are privileged instructions and will fault in a normal user-space process. The runnable hardware example in this repository is ``examples/hw_test.ess``, which uses safe instructions and verifies exact output bytes. None of these facilities is mandatory: ``examples/cli_wordcount.ess``, ``examples/kv_config_parser.ess``, and ``examples/algo_sort_search.ess`` are ordinary applications built from strings, vectors, sessions, and byte pointers.

This closeness has a cost: the programmer is responsible for address validity, pointer arithmetic, calling conventions inside ``asm``, and register conflicts. E// does not pretend otherwise. The next chapter sets up the toolchain; the language reference states the rules explicitly.

.. _6-portability-without-a-portable-runtime:

6. Portability without a portable runtime
-----------------------------------------

The compiler is split so that the language front end never hard-codes an operating system or an instruction set:

- ``src/codegen_*.c`` emits NASM or GNU-as instructions and calls named helpers.
- ``src/target.c`` maps ``--target`` to a backend, register table, and byte order.
- ``src/platform.h`` declares the helper emitters and the assemble/link hook; ``src/platform.c`` dispatches to the selected layer.
- ``platform_linux.c`` owns Linux syscall numbers, ``_start``, ``mmap``, sockets, and process creation; the freestanding, x86-16, ARM32, and RISC-V layers own their own firmware interfaces.

A new platform layer can implement the same hooks without touching the parser or analyzer. The E//VM takes a different route: it interprets a compact bytecode with a fixed slot file and its own arena bookkeeping, so programs that fit the bytecode subset can run without native code generation.

This is “portable” in the honest sense: the language core is target-independent, six native backends cover x86-64/32/16, ARM32, and RISC-V, and the VM is the escape hatch for a smaller, portable subset. The everyday applications in ``examples/`` run on the default Linux backend; the bare-metal examples run on the freestanding and embedded targets.

.. _7-what-e-refuses-to-become:

7. What E// refuses to become
-----------------------------

E// is not trying to win a feature checklist. The following are explicitly out of scope for the current design:

- a package manager or dependency resolver,
- a build manifest language,
- a macro system,
- a borrow checker with lifetime inference,
- a garbage collector,
- an optimizer that hides memory traffic,
- a stable ABI for libraries.

Those are reasonable features for other languages. Adding them here would violate the size and predictability constraints that make E// useful. The project grows by making the existing layers more capable — more syscalls, more architectures, a richer bit layout model — not by wrapping the language in a platform.

.. _8-the-contract:

8. The contract
---------------

In one paragraph: E// is a universal, general-purpose language built as a direct answer to C++ and Rust-era bloat. It gives everyday programs explicit memory regions, explicit ownership transfer, explicit byte order, explicit instruction bytes, and a toolchain small enough to audit. It compiles in milliseconds, frees memory deterministically without GC or a borrow checker, and never hides a barrier between ``@high`` ergonomics and ``@low`` hardware control. In exchange, it expects you to know what a pointer is, to keep track of your arenas, and to read the assembly when it matters. That is the trade. The rest of this documentation is the detail behind it.

.. _9-do-not-become-independent:

9. DO NOT BECOME INDEPENDENT!
-----------------------------

E// will never become fully independent from C. With the core codebase written in strict C99 (``src/``), it makes no sense to convert the entire language base and compiler into native E//. Therefore, the C99 foundation will remain intact permanently—unlike languages such as Zig where almost everything is written in the language itself, making it harder to inspect and understand how the compiler handles software and syntax under the hood.

10. Why a IBM Class Efficiency?
-----------------------------

E//, for its part, although that has already been said, they ask why. Well, E// must adhere to the previous philosophy that developers felt heavily limited by the hardware. So, this language tries to enter that realm (that it can compile on processors with low clock speeds and a single core : that's the challenge). Can it be the fastest? Yes. Can it be supersonic speed? Yes and no. Practically speaking, E// is based heavily on assembly, but in a readable code format.

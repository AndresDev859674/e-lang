.. _09-compiler-internals:

=======================
09 — Compiler Internals
=======================

This chapter describes the reference compiler in ``src/``: what each stage does, the data it passes on, and the implementation limits you will hit. The compiler is roughly 4,500 lines of C99 and builds with no dependencies beyond a C compiler.

.. _1-pipeline:

1. Pipeline
-----------

.. code-block:: text

   .ess source
      │
      ├─ lexer_tokenize()      src/frontend/lexer.c       bytes → TokenList
      │
      ├─ parser_parse()        src/frontend/parser.c      TokenList → Program AST
      │
      ├─ analyzer_analyze()    src/frontend/analyzer.c    names, slots, types, ownership
      │
      ├─ codegen_x86_64()      src/codegen/codegen_x86_64.c  → NASM → nasm → ld → ELF
      │
      └─ codegen_bytecode()    src/codegen/codegen_bytecode.c → Bytecode → .essb / VM

``src/main.c`` owns the pipeline. It validates the ``.ess`` suffix, reads the whole file into memory, runs the stages in order, and cleans up on any failure. There is no intermediate object cache and no incremental build; every invocation recompiles from source.

The analyzer is mandatory for both backends. The bytecode generator assumes slots and endianness have already been resolved, just like the native generator.

.. _2-lexer:

2. Lexer
--------

``lexer_tokenize()`` scans the entire buffer into a growable ``TokenList``. Each token records its source line. The lexer recognizes:

- ``//`` line comments. Block comments are not supported.
- Identifiers: ``[A-Za-z_][A-Za-z0-9_]*``.
- Decimal integers, ``0x`` hex, and ``0b`` binary. Underscores are allowed only in binary literals (``0b1010_0011``).
- String literals with escapes ``\n``, ``\r``, ``\t``, ``\0``, ``\\``, and ``\"``. Newlines inside strings are an error.
- Keywords: ``fn``, ``let``, ``ret``, ``arena``, ``move``, ``reg``, ``opbin``, ``asm``, ``if``, ``else``, ``while``.
- Operators and punctuation, including two-character ``->``, ``==``, ``!=``, ``<=``, ``>=``, ``<<``, ``>>``.

Everything else is rejected with ``line N: unexpected character 'c'``. There are no character literals, floats, or preprocessor directives.

Integer overflow is checked during scanning; a literal larger than ``LLONG_MAX`` reports ``integer literal is too large``.

.. _3-parser:

3. Parser
---------

``parser_parse()`` is a recursive-descent parser over the token list. It produces a ``Program`` that owns:

.. code-block:: c

   typedef struct {
       Function *functions;
       size_t function_count;
       BitStruct *bitstructs;
       size_t bitstruct_count;
       StringLiteral *strings;
       size_t string_count;
       int default_endian;
   } Program;

Top-level syntax:

.. code-block:: ebnf

   program    = { function | endian_bitstruct | bitstruct } ;
   function   = "fn" IDENT "(" ")" "->" type "{" { statement } "}" ;
   bitstruct  = [ "@endian" "(" ("big" | "little") ")" ] "bitstruct" IDENT
                "{" { field } "}" ;
   field      = IDENT ":" type ";" | "pad" ":" INTEGER ";" ;

A function with any parameter is rejected at parse time:

.. code-block:: console

   $ ./essc /tmp/param.ess -o /tmp/param
   essc: /tmp/param.ess: line 1: parameters are not supported

The return type is parsed and stored, but it is not checked against ``ret`` expressions or against falling off the end. It is documentation plus a syntax requirement.

.. _statements:

Statements
~~~~~~~~~~

+---------------+--------------------------------------+
| Statement     | Syntax                               |
+===============+======================================+
| Let           | ``let name: type = expr;``           |
+---------------+--------------------------------------+
| Register      | ``reg regname name: type = expr;``   |
+---------------+--------------------------------------+
| Assignment    | ``name = expr;``                     |
+---------------+--------------------------------------+
| Indexed store | ``name[index] = expr;``              |
+---------------+--------------------------------------+
| Call          | ``name(args);``                      |
+---------------+--------------------------------------+
| Return        | ``ret expr;``                        |
+---------------+--------------------------------------+
| Block         | ``{ statements }``                   |
+---------------+--------------------------------------+
| Arena         | ``arena N { statements }``           |
+---------------+--------------------------------------+
| If            | ``if (expr) { ... } [else { ... }]`` |
+---------------+--------------------------------------+
| While         | ``while (expr) { ... }``             |
+---------------+--------------------------------------+
| Raw bytes     | ``raw { bytes }``                    |
+---------------+--------------------------------------+
| Opcode        | ``opbin name;`` or ``opbin byte;``   |
+---------------+--------------------------------------+
| Inline asm    | ``asm { "line" ... }``               |
+---------------+--------------------------------------+

``else if`` is not special syntax. The parser expects ``{`` immediately after ``else``, so ``else if (...)`` is a parse error; nest a block instead.

There is no ``for``, ``break``, ``continue``, ``switch``, ``return`` without a value, or standalone expression statement.

.. _expressions:

Expressions
~~~~~~~~~~~

Precedence, lowest first:

+----------------+--------------------------------------------------------------------------------------------------------+
| Level          | Operators                                                                                              |
+================+========================================================================================================+
| comparison     | ``==`` ``!=`` ``<`` ``<=`` ``>`` ``>=``                                                                |
+----------------+--------------------------------------------------------------------------------------------------------+
| bitwise or     | ``\|``                                                                                                 |
+----------------+--------------------------------------------------------------------------------------------------------+
| bitwise xor    | ``^``                                                                                                  |
+----------------+--------------------------------------------------------------------------------------------------------+
| bitwise and    | ``&``                                                                                                  |
+----------------+--------------------------------------------------------------------------------------------------------+
| shift          | ``<<`` ``>>``                                                                                          |
+----------------+--------------------------------------------------------------------------------------------------------+
| additive       | ``+`` ``-``                                                                                            |
+----------------+--------------------------------------------------------------------------------------------------------+
| multiplicative | ``*`` ``/`` ``%``                                                                                      |
+----------------+--------------------------------------------------------------------------------------------------------+
| primary        | literals, names, ``name[index]``, ``(...)``, ``alloc(...)``, ``bitpack(...)``, builtins, ``move name`` |
+----------------+--------------------------------------------------------------------------------------------------------+

All binary operators are left-associative. There are **no unary operators**: ``-x``, ``!x``, and ``~x`` do not parse. Use subtraction from zero (``0 - x``) or explicit arithmetic instead.

``alloc`` and ``bitpack`` arguments are parsed with ``parse_primary``, not ``parse_expr``. That is why arithmetic must be parenthesized:

.. code-block:: text

   alloc((8 + 8))                 // accepted
   bitpack(Flags, (x + 1), 0b11)  // accepted
   alloc(8 + 8)                   // error: expected ')' after alloc size

The restriction is visible in the code: both constructs call ``parse_primary`` for their operands.

.. _ast-ownership:

AST ownership
~~~~~~~~~~~~~

Expressions and statements embed child pointers. ``ast.c`` provides append helpers (``ast_add_stmt``, ``ast_add_child_stmt``, ``ast_add_arg``, ``ast_add_field``, ``ast_add_string``). Strings are copied and appended to ``Program.strings``; there is no deduplication, so two identical literals produce two ``str_N`` labels with identical bytes. ``ast_free_program`` walks the tree once.

.. _4-analyzer:

4. Analyzer
-----------

``analyzer_analyze()`` runs before either backend. It does five jobs:

1. Reject duplicate function names and require a ``main``.
2. Resolve every identifier to a symbol.
3. Assign stack slots and compute scope stack sizes.
4. Resolve types, pointer element sizes, and byte order.
5. Enforce ``move`` and arena lifetime rules.

Each function is analyzed with a fresh ``Ctx``; names do not cross function boundaries and there are no globals.

.. _scopes-and-slots:

Scopes and slots
~~~~~~~~~~~~~~~~

.. code-block:: c

   #define MAX_SYMBOLS  128
   #define MAX_SCOPES   32
   #define MAX_ARENAS   64

The analyzer keeps a flat symbol array and a stack of scope start indices. ``enter_scope()`` records the current symbol count; ``leave_scope()`` pops back to it and returns each symbol's slot to a free list. Sibling scopes therefore reuse the same slots. Slot numbers are assigned in declaration order, with freed slots reused LIFO.

.. code-block:: c

   static size_t alloc_slot(Ctx *ctx)
   {
       if (ctx->free_count > 0) {
           return ctx->free_slots[--ctx->free_count];
       }
       if (ctx->next_slot < MAX_SYMBOLS) {
           return ctx->next_slot++;
       }
       return 0;
   }

``analyze_block()`` counts only *direct* ``let`` and ``arena`` statements for the block's reservation:

.. code-block:: c

   for (i = 0; i < count; ++i) {
       if (body[i].kind == STMT_LET) {
           ++locals;
       } else if (body[i].kind == STMT_ARENA) {
           locals += 2;
       }
   }
   *out_stack_bytes = ((locals + 1) / 2) * 16;

Nested blocks compute their own ``stack_bytes`` and emit their own ``sub rsp`` / ``add rsp`` pair. An arena reserves 16 extra bytes for its base pointer and used offset, then adds its body's direct locals.

``MAX_SYMBOLS`` is a hard cap on simultaneously live names in one function: 128. There is no diagnostic when the cap is reached. A declaration beyond it is silently dropped, and a later use reports ``undeclared``. Tested:

.. code-block:: console

   $ # 128 locals: works
   $ ./essc /tmp/m128.ess -o /tmp/m128 && /tmp/m128; echo $?
   128
   $ # 129 locals: the 129th name is not registered
   $ ./essc /tmp/m129.ess -o /tmp/m129
   essc: /tmp/m129.ess: line 131: undeclared 'v129'

The scope stack is capped at 32 nested scopes. Beyond that, ``enter_scope()`` stops recording starts, so scope cleanup degrades. Keep nesting shallow.

Arenas are capped at 64 ``arena`` statements per function with a real diagnostic:

.. code-block:: console

   essc: file.ess: line N: too many arenas

.. _symbol-resolution-and-byte-order:

Symbol resolution and byte order
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

``check_expr()`` handles ``EXPR_IDENT``, ``EXPR_INDEX``, ``EXPR_MOVE``, ``EXPR_ALLOC``, ``EXPR_BINARY``, ``EXPR_BITPACK``, and ``EXPR_BUILTIN``.

When a symbol is declared, the analyzer stores its type, width, resolved endian, physical register (if any), arena owner, and slot. Pointer element size is derived from the target width:

.. code-block:: c

   expr->elem_size = symbol->type == TYPE_PTR ? width_bytes(symbol->width) : 1;

``width_bytes()`` rounds up to the storage class: 1–8 bits → 1 byte, 9–16 → 2, 17–32 → 4, 33–64 → 8. This is why ``u12`` accesses are 2 bytes wide and swaps are applied at 16 bits.

``resolve_endian()`` folds ``ENDIAN_DEFAULT`` to ``program->default_endian``, which ``main.c`` sets from ``--endian``. The analyzer never rewrites host order; it records the *declared* order, and the backend decides whether a swap is needed for the current host.

For a direct ``bitpack`` store, the analyzer copies the resolved bitstruct endian onto the store only when the value is an ``EXPR_BITPACK`` with an explicit layout. An intermediate ``let`` erases that link; the later store uses the pointer's endian. This is the behavior documented in `07-ENDIANNESS.md <07-ENDIANNESS.rst>`_.

.. _ownership:

Ownership
~~~~~~~~~

``resolve()`` checks the symbol table and then the expired-arena list. A ``move`` marks ``symbol->moved = 1`` immediately. Every later lookup of that symbol fails:

.. code-block:: console

   essc: examples/fail_move.ess: line 6: use of moved 'buf'

Because the check is a linear traversal, a move inside an ``if`` or ``while`` marks the symbol moved for all following source, regardless of runtime reachability. There is no data-flow graph.

Arena expiry is recorded in ``leave_scope()`` when the scope being closed is an arena body:

.. code-block:: c

   if (arena_scope && symbol->arena_id > 0 && !symbol->moved && ...) {
       ctx->expired[ctx->expired_count].name = symbol->name;
       ...
   }

The expired list is append-only for the function. A later lookup that misses active symbols checks it and reports:

.. code-block:: console

   essc: examples/fail_scope.ess: line 6: arena pointer 'p' out of scope

The expired list is also capped at ``MAX_SYMBOLS``; at that point early entries are not overwritten, but later escapes may go unreported.

.. _type-checking:

Type checking
~~~~~~~~~~~~~

E// deliberately does not type-check arithmetic or assignments. The analyzer records a type only for identifiers and moves. ``let x: u16 = some_u64_value;`` is accepted and stored as a 64-bit expression; the declared width affects storage endianness, not truncation. Pointer-typed declarations accept integer literals as raw addresses:

.. code-block:: text

   let vga: ptr<u16> = 0xB8000;

This is intentional. The compiler blocks memory-ownership errors, not type-conversion choices. The only structural checks are:

- ``alloc`` only inside an arena,
- unknown/expired/moved names,
- builtin arity,
- bitpack field count and total width,
- raw byte range,
- register names in ``reg`` declarations (``rbp`` and ``rsp`` are rejected),
- duplicate functions and missing ``main``.

.. _5-native-backend:

5. Native backend
-----------------

``codegen_x86_64()`` emits NASM text. It performs no optimization passes. Expressions are evaluated into a requested register, with ``rax`` as the default accumulator. Binary expressions evaluate the left side, push it, evaluate the right into ``rax``, move the right to ``r11``, pop the left back into ``rax``, and apply the instruction.

.. code-block:: nasm

   ; a + b
   mov rax, [rbp-8]     ; a
   push rax
   mov rax, [rbp-16]    ; b
   mov r11, rax
   pop rax
   add rax, r11

There is no register allocator beyond this fixed scratch convention. The full list of scratch registers is in `06-HARDWARE-AND-BINARY.md <06-HARDWARE-AND-BINARY.rst#register-hazards>`_.

Operator lowering:

+--------------------+---------------------------------+------------------------------------+
| Operator           | Instruction                     | Notes                              |
+====================+=================================+====================================+
| ``+`` ``-`` ``*``  | ``add`` ``sub`` ``imul``        | 64-bit                             |
+--------------------+---------------------------------+------------------------------------+
| ``/`` ``%``        | ``xor edx, edx; div r11``       | **unsigned**, 128/64 divide        |
+--------------------+---------------------------------+------------------------------------+
| ``<<`` ``>>``      | ``shl`` / ``shr`` by ``cl``     | **logical** right shift            |
+--------------------+---------------------------------+------------------------------------+
| ``&`` ``\|`` ``^`` | ``and`` ``or`` ``xor``          | bitwise                            |
+--------------------+---------------------------------+------------------------------------+
| comparisons        | ``cmp`` + ``setcc`` + ``movzx`` | **signed** (``setl``, ``setg``, …) |
+--------------------+---------------------------------+------------------------------------+

``if`` and ``while`` conditions with a comparison are fused into a single branch on the inverse condition:

.. code-block:: nasm

   ; if (x < y) { ... }
   mov rax, [rbp-8]
   push rax
   mov rax, [rbp-16]
   mov r11, rax
   pop rax
   cmp rax, r11
   jge .if_end_1

Non-comparison conditions use ``test rax, rax; jz label``.

Slot ``s`` maps to ``[rbp - 8*(s+1)]``. A function emits its prologue, its body, then an unconditional ``mov rax, 0; mov rsp, rbp; pop rbp; ret`` so a fall-through returns zero. ``ret`` statements emit the same epilogue earlier; code after a ``ret`` in the same block is still emitted but unreachable.

Every function in the ``Program`` is emitted as a label. Only ``main`` is called by ``_start``, and there is no syntax for calling another E// function.

The backend also emits ``.rodata`` string blobs, the ``_start`` entry, and all platform helpers. See `08-SYSCALLS-AND-ABI.md <08-SYSCALLS-AND-ABI.rst>`_.

.. _6-link-step:

6. Link step
------------

The native path writes ``<output>.asm``, assembles it, links an ELF, and deletes intermediates:

.. code-block:: text

   nasm -f elf64 <output>.asm -o <output>.o && ld <output>.o -o <output>

``platform_assemble_and_link()`` in ``src/platform/platform_linux.c`` builds this command with ``snprintf`` into a 1024-byte buffer and runs it with ``system()``. Paths containing shell metacharacters inside the double quotes would be interpreted by the shell; this is a known limitation of the bootstrap implementation. On failure, the generated ``.asm`` is kept and its path is printed.

With ``--emit-asm``, the ``.asm`` file is retained after a successful link. With ``--emit-bytecode``, no assembler is invoked; the output is ``.essb`` by default. With ``--vm``, the bytecode runs in-process and the process exit status is the VM's ``main`` return value.

.. _7-diagnostics:

7. Diagnostics
--------------

All front-end errors are one line:

.. code-block:: text

   essc: <file>: line N: <message>

or, for program-wide errors:

.. code-block:: text

   essc: <file>: <message>

Examples from the current compiler:

.. code-block:: console

   $ ./essc /tmp/nomain.ess -o /tmp/nomain
   essc: /tmp/nomain.ess: no 'main' function

   $ ./essc /tmp/dup.ess -o /tmp/dup
   essc: /tmp/dup.ess: line 2: duplicate function 'main'

   $ ./essc /tmp/callarity.ess -o /tmp/callarity
   essc: /tmp/callarity.ess: line 1: sys_write needs 3 arguments

   $ ./essc /tmp/bpack.ess -o /tmp/bpack
   essc: /tmp/bpack.ess: line 2: bitpack needs 2 values

   $ ./essc /tmp/byte.ess -o /tmp/byte
   essc: /tmp/byte.ess: line 1: byte out of range

   $ ./essc /tmp/nomove.ess -o /tmp/nomove
   essc: /tmp/nomove.ess: line 1: undeclared 'y'

Error buffers are 256 bytes (``char err[256]`` in ``main.c``). A pathological message can be truncated, but no message in the current compiler approaches that.

There is no warning system. Unused variables, implicit widening, impossible conditions, shadowing, and raw address assignments never produce diagnostics.

.. _8-build-and-tests:

8. Build and tests
------------------

.. code-block:: console

   $ make              # builds ./essc and ./essvm
   $ make test         # core language checks plus the bootstrap
   $ make bootstrap    # E// compiles E// to stage1, then stage2
   $ make test-advanced
   $ make test-endian
   $ make clean

``CFLAGS`` is fixed to ``-std=c99 -Wall -Wextra -pedantic``. Sources are organized as ``src/*.c`` (entry point, target table, shared utilities) plus the ``frontend/``, ``codegen/``, ``platform/``, and ``vm/`` subdirectories; the Makefile adds each directory to the include path. ``essc`` is built from every source except ``src/vm/essvm.c``; ``essvm`` links only ``src/vm/essvm.c``, ``src/vm/vm.c``, ``src/vm/bytecode.c``, and ``src/common.c``. Object files under ``build/`` mirror this layout. The VM therefore cannot depend on the compiler front end.

The test targets are shell-driven. They compile examples, compare stdout, compare exact bytes with ``cmp``, check rejection messages, run the self-hosted compiler, and exercise the TCP server with a Python client. There is no unit-test framework.

.. _9-implementation-limits:

9. Implementation limits
------------------------

+-------------------------------+-----------------+-------------------------------------+
| Limit                         | Value           | Behavior                            |
+===============================+=================+=====================================+
| Live symbols per function     | 128             | extra declarations silently dropped |
+-------------------------------+-----------------+-------------------------------------+
| Nested scopes tracked         | 32              | deeper nesting degrades cleanup     |
+-------------------------------+-----------------+-------------------------------------+
| Arena statements per function | 64              | ``too many arenas``                 |
+-------------------------------+-----------------+-------------------------------------+
| User function parameters      | none            | parse error                         |
+-------------------------------+-----------------+-------------------------------------+
| User function calls           | none            | only ``main`` invoked               |
+-------------------------------+-----------------+-------------------------------------+
| Globals / modules             | none            | each function isolated              |
+-------------------------------+-----------------+-------------------------------------+
| Struct types                  | bitstructs only | no general structs/arrays           |
+-------------------------------+-----------------+-------------------------------------+
| Unary operators               | none            | no ``-x``, ``!x``, ``~x``           |
+-------------------------------+-----------------+-------------------------------------+
| ``else if``                   | none            | requires a block                    |
+-------------------------------+-----------------+-------------------------------------+
| Block comments                | none            | only ``//``                         |
+-------------------------------+-----------------+-------------------------------------+
| Type checking                 | minimal         | widening/raw addresses allowed      |
+-------------------------------+-----------------+-------------------------------------+
| Optimization                  | none            | straight AST traversal              |
+-------------------------------+-----------------+-------------------------------------+
| Shell-safe paths              | not guaranteed  | ``system()`` link command           |
+-------------------------------+-----------------+-------------------------------------+

These are engineering tradeoffs, not hidden behavior. The compiler is small enough to read end-to-end, and the error surface is correspondingly small.

.. _10-next:

10. Next
--------

The self-hosted compiler and its relationship to this reference implementation are covered in `10-SELF-HOSTING.md <10-SELF-HOSTING.rst>`_.

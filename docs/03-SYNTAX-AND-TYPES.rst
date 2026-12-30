.. _03-syntax-and-types:

=====================
03 — Syntax and Types
=====================

This is the reference for the language as implemented by ``src/lexer.c``, ``src/parser.c``, and ``src/analyzer.c``. It describes the real surface, including the gaps.

.. _1-program-structure:

1. Program structure
--------------------

A ``.ess`` file is a sequence of function definitions and bitstruct definitions:

.. code-block:: ebnf

   program     = { function | extern_function | test_block | bitstruct | struct |
                   const_decl | enum_decl } ;
   function    = "fn" IDENT "(" [ param { "," param } ] ")"
                 [ "->" type ] "{" { statement } "}" ;
   extern_function = "extern" "fn" IDENT "(" [ param { "," param } ] ")"
                 [ "->" type ] ";" ;
   test_block  = "test" STRING "{" { statement } "}" ;
   param       = IDENT ":" type ;
   const_decl  = "const" IDENT ":" type "=" expression ";" ;
   enum_decl   = "enum" IDENT "{" IDENT [ "=" expression ]
                 { "," IDENT [ "=" expression ] } "}" [ ";" ] ;
   struct      = "struct" IDENT "{" { field } "}" ;
   bitstruct   = [ "@endian" "(" ( "big" | "little" ) ")" ]
                 "bitstruct" IDENT "{" { field } "}" ;
   field       = IDENT ":" type [ "[" INTEGER "]" ] [ "," | ";" ] |
                 "pad" ":" INTEGER ";" ;

- At least one function must exist, and it must be named ``main`` — unless ``--test`` synthesizes one from the file's test blocks.
- Function names must be unique.
- Parameters are ``name: type`` pairs, separated by commas. They are ordinary locals inside the function and may be reassigned.
- ``-> type`` is optional. A function without it is a procedure; it still returns ``u64`` ``0`` when it falls off the end.
- Every function is emitted, and any function can be called from E// source, including recursively. ``main`` is the one invoked by the generated ``_start``.
- There are no global variables, imports, or modules. ``bitstruct`` and ``struct`` are the only type declarations.

Minimal program:

.. code-block:: text

   fn main() -> u64 {
       ret 0;
   }

Functions and calls
~~~~~~~~~~~~~~~~~~~

.. code-block:: text

   fn add(a: u64, b: u64) -> u64 {
       ret a + b;
   }

   fn fact(n: u64) -> u64 {
       if (n <= 1) {
           ret 1;
       }
       ret n * fact(n - 1);
   }

   fn main() -> u64 {
       let x: u64 = add(10, 20);      // call in an expression
       let f: u64 = fact(x - 10);     // recursion
       add(x, f);                    // call as a statement (result discarded)
       ret 0;
   }

- Calls are ``name(arg, ...)``. The analyzer checks the name and the argument count against the declaration.
- Arguments are evaluated left to right.
- The return value is the function's ``ret`` expression, or ``0`` when execution reaches the closing brace.
- Native backends pass arguments using the target's integer calling convention (registers first, then the stack); the callee materializes parameters into ordinary stack slots.

External functions
~~~~~~~~~~~~~~~~~~~

.. code-block:: text

   extern fn SDL_Init(flags: u32) -> u32;
   extern fn SDL_Delay(ms: u32) -> u64;

- ``extern fn`` declares a bodyless C-ABI function. It has no ``{ ... }`` block and ends with ``;``.
- The name is emitted as an external assembler symbol (``extern`` in NASM, ``.extern`` in GNU ``as``), and calls use the target's C calling convention.
- Link the providing library with ``-l<lib>`` (and ``-L<path>`` for a search directory). On ELF targets the compiler passes the platform dynamic loader and the ``-l`` flags to ``ld``.
- Extern declarations participate in name resolution and arity checking like ordinary functions. ``main`` cannot be extern, and the bytecode backend rejects extern calls.

.. _test-blocks:

Test blocks
~~~~~~~~~~~

.. code-block:: text

   test "crc32 known vector" {
       let data: ptr<u8> = "123456789";
       assert((crc32(data, 9) & 0xFFFFFFFF) == 0xCBF43926);
   }

- A ``test`` block is a top-level declaration whose body holds ordinary statements. The description string names it in output. The body cannot contain ``ret``: a test block is not a function you return from.
- ``essc --test file.ess -o runner`` builds a synthetic ``main()`` that runs every test block in declaration order (including blocks pulled in by ``use``), prints ``[PASS] <description>`` after each passing block and an ``N passed`` summary, then exits ``0``. An existing user ``main()`` is replaced, so ``--test`` runs only the test blocks.
- A failed ``assert`` writes ``essc: assert failed: test "<description>", line <N>`` to stderr and exits ``1`` immediately; that block gets no ``[PASS]`` line.
- A normal build (``essc file.ess -o out``) strips every test block before analysis, so production binaries and bare-metal images carry zero test overhead. A file with only test blocks and no ``main()`` therefore compiles under ``--test`` alone.
- ``--test`` combines with ``-dr`` and with every native target. The bytecode backend is a subset (see `§11 <11-current-limitations_>`_): because ``assert`` lowers to ``if``, test programs that use it do not compile to bytecode yet.
- ``assert`` is also allowed in ordinary functions, where the failure message names only the source line.

.. _2-comments-and-whitespace:

2. Comments and whitespace
--------------------------

Both ``//`` line comments and C-style ``/* ... */`` block comments are supported:

.. code-block:: text

   /* This comment spans
      two lines. */
   fn main() -> u64 {
       // A line comment lasts to the end of the line.
       ret 0; /* A block comment can follow code. */
   }

- A block comment may contain newlines; each newline advances the lexer's line counter, so tokens and diagnostics after the comment keep their real line numbers.
- Block comments do not nest. The first ``*/`` closes the comment.
- An unclosed block comment is rejected at EOF with a one-line diagnostic: ``line N: unterminated block comment``, where ``N`` is the line on which the comment began.

Whitespace (spaces, tabs, newlines, carriage returns) is insignificant except as a token separator.

.. _3-literals:

3. Literals
-----------

.. _integer-literals:

Integer literals
~~~~~~~~~~~~~~~~

.. code-block:: text

   let a: u64 = 42;
   let b: u64 = 0xFF;
   let c: u64 = 0b1011_0010;
   let d: u64 = 0b1111;

+-------------+-----------------------------------------+------------------------------------------------------+
| Form        | Example                                 | Notes                                                |
+=============+=========================================+======================================================+
| Decimal     | ``42``                                  | digits ``0-9``                                       |
+-------------+-----------------------------------------+------------------------------------------------------+
| Hexadecimal | ``0xFF``, ``0Xcc``                      | ``0x``/``0X``, at least one hex digit                |
+-------------+-----------------------------------------+------------------------------------------------------+
| Binary      | ``0b1010``, ``0B1010``, ``0b1011_0010`` | ``0b``/``0B``; underscores ignored; at least one bit |
+-------------+-----------------------------------------+------------------------------------------------------+

All integer literals are stored as a signed 64-bit value. There is no suffix syntax, no character literal, and no floating point.

.. _string-literals:

String literals
~~~~~~~~~~~~~~~

.. code-block:: text

   let s: ptr<u8> = "Hello\n";
   let raw: ptr<u8> = "\x41"; // ERROR: \x is not an escape

Supported escapes:

+--------+----------+
| Escape | Byte     |
+========+==========+
| ``\n`` | ``0x0A`` |
+--------+----------+
| ``\r`` | ``0x0D`` |
+--------+----------+
| ``\t`` | ``0x09`` |
+--------+----------+
| ``\0`` | ``0x00`` |
+--------+----------+
| ``\\`` | ``0x5C`` |
+--------+----------+
| ``\"`` | ``0x22`` |
+--------+----------+

String literals are not NUL-terminated in the source value. The native backend appends a NUL byte when emitting each literal into ``.rodata``, so a string can be passed to path/command syscalls. The literal's length is the length before that appended NUL.

A newline inside a string is an error (``unterminated string literal``). An unknown escape is an error (``unknown escape sequence``).

.. _4-types:

4. Types
--------

E// stores every variable in a 64-bit slot (or a physical register), but the declared type carries width and byte-order metadata used by loads, stores, and pointer indexing.

.. _integer-and-bit-exact-types:

Integer and bit-exact types
~~~~~~~~~~~~~~~~~~~~~~~~~~~

+------------+------------------------+-------+
| Syntax     | Meaning                | Width |
+============+========================+=======+
| ``u8``     | unsigned byte          | 8     |
+------------+------------------------+-------+
| ``u16``    | unsigned word          | 16    |
+------------+------------------------+-------+
| ``u64``    | unsigned double word   | 64    |
+------------+------------------------+-------+
| ``u<N>``   | generic unsigned width | 1–64  |
+------------+------------------------+-------+
| ``bin<N>`` | fixed bit width        | 1–64  |
+------------+------------------------+-------+

``u32`` is accepted through the generic ``u<N>`` rule, as are ``u1``, ``u4``, ``u63``, and so on. ``u8``, ``u16``, and ``u64`` are recognized as special cases but behave like ``u<N>`` with the same widths.

.. code-block:: text

   let byte: u8 = 0xFF;
   let nibble: u4 = 0b1010;
   let tiny: u1 = 1;
   let wide: u63 = 7;
   let bits: bin<4> = 0b1010;

The declared width primarily affects:

- byte-order conversion (``width > 8`` can be swapped),
- pointer target size for ``ptr<T>``,
- bitstruct field layout.

Arithmetic itself is 64-bit. Assigning a ``u8`` value to a ``u64`` variable, or a ``u64`` value to a ``u8``, is allowed and is not diagnosed.

.. _pointer-types:

Pointer types
~~~~~~~~~~~~~

.. code-block:: text

   let p: ptr<u8> = "text";
   let q: ptr<u16> = 0xB8000;
   let r: ptr<be_u32> = 0x4000;

- ``ptr<T>`` stores an address in a 64-bit slot.
- ``T`` may be ``u8``, ``u16``, ``u32``, ``u64``, or a declared ``struct``.
- The pointer's element size is the target width in bytes, or the struct's byte size.
- The pointer's byte order comes from ``T`` (``be_u16``, ``le_u32``, or default).
- ``ptr<bin<8>>`` and ``ptr<u4>`` are rejected: the target must be exactly 8/16/32/64 bits.

**Indexing is element-scaled.** For ``let p: ptr<u32> = base;``, ``p[i]`` addresses ``base + i * 4`` and loads/stores four bytes. Struct pointers use the struct's byte size as the stride, so ``p[i].field`` walks an array of structs. The bytecode VM uses the same element scaling.

.. code-block:: text

   arena 64 {
       let mem: ptr<u8> = alloc(16);
       let w: ptr<u32> = mem;
       w[1] = 0x11223344;   // writes at mem + 4, four bytes wide
   }

.. _explicit-byte-order-types:

Explicit byte-order types
~~~~~~~~~~~~~~~~~~~~~~~~~

+------------+-------+---------------+
| Syntax     | Width | Byte order    |
+============+=======+===============+
| ``be_u16`` | 16    | big-endian    |
+------------+-------+---------------+
| ``be_u32`` | 32    | big-endian    |
+------------+-------+---------------+
| ``be_u64`` | 64    | big-endian    |
+------------+-------+---------------+
| ``le_u16`` | 16    | little-endian |
+------------+-------+---------------+
| ``le_u32`` | 32    | little-endian |
+------------+-------+---------------+
| ``le_u64`` | 64    | little-endian |
+------------+-------+---------------+

These can be used as scalar types or as pointer targets:

.. code-block:: text

   let port: be_u16 = 8080;          // logical value preserved
   let wire: ptr<be_u16> = buf;      // bytes written big-endian

A scalar ``be_*`` value keeps its logical numeric value across reads and arithmetic; the native backend swaps the storage representation at slot boundaries. A typed pointer applies the swap at the memory load/store instead. Details and generated instructions are in `07-ENDIANNESS.md <07-ENDIANNESS.rst>`_.

.. _bitstructs:

Bitstructs
~~~~~~~~~~

.. code-block:: text

   @endian(big)
   bitstruct NetHeader {
       src_port: u16;
       dst_port: u16;
       length: u32;
   }

- Fields are packed into one integer value; the total width must be 1–64 bits when used by ``bitpack``.
- Each field's width comes from its type (or from ``pad: N;``).
- ``pad: N;`` reserves ``N`` zero-filled bits.
- ``@endian(big)`` places the first field in the most significant bits; ``@endian(little)`` places it in the least significant bits.
- An unannotated bitstruct uses the program default (``little``, or ``--endian=big``).
- A bitstruct is not a runtime object. You create a value with ``bitpack(...)`` and read it back with shifting/masking or by storing it through a pointer.

.. code-block:: text

   bitstruct Flags {
       low: u4;
       pad: 4;
       high: u4;
   }

   fn main() -> u64 {
       let v: u64 = bitpack(Flags, 0b1010, 0b11);
       // v = 0x30A
       ret 0;
   }

Structs and fixed arrays
~~~~~~~~~~~~~~~~~~~~~~~~

.. code-block:: text

   struct Vec2 {
       x: u64,
       y: u64,
   }

   fn main() -> u64 {
       let v: Vec2;                 // zero-filled local struct
       v.x = 10;
       v.y = 20;

       let arr: u64[4];             // fixed array, zero-filled
       arr[2] = 42;

       let pts: Vec2[2];
       pts[1].x = 99;

       arena 64 {
           let p: ptr<Vec2> = alloc(sizeof(Vec2));
           p.y = v.x + 5;
       }
       ret 0;
   }

- ``struct`` fields are laid out in declaration order with natural alignment (1, 2, 4, or 8 bytes), padding between fields as needed, and a total size rounded up to the struct's alignment.
- ``sizeof(Vec2)``, ``sizeof(u64)``, and ``sizeof(expression)`` yield the byte size of a type or value.
- A local struct or array occupies a contiguous block of stack slots; it is zero-filled when declared without an initializer.
- Field access is ``value.field`` for a local struct and ``pointer.field`` for a ``ptr<Struct>`` (the pointer is dereferenced automatically).
- ``T[N]`` declares an array of ``N`` elements. ``arr[i]`` and ``ptr[i]`` are element-scaled, and ``pts[i].field`` combines both.
- An array identifier decays to the address of its first element when passed to a function expecting ``ptr<T>``.
- Aggregate initializers, whole-struct assignment, and struct return-by-value are not supported; assign fields or elements individually. The bytecode backend rejects struct and array values.
- Aggregate literals initialize locals in one expression: ``Vec2 { x: 10 }`` for structs (omitted fields are zero) and ``[1, 2]`` for arrays (trailing elements are zero). Literals may nest, may use ``const``/``enum`` values, and are only accepted in a ``let`` initializer.
- Unknown or duplicate struct fields and array literals longer than ``N`` are compile errors.

Constants and enumerations
~~~~~~~~~~~~~~~~~~~~~~~~~~

.. code-block:: text

   const MAX_ITEMS: u64 = 64;
   enum State { IDLE = 0, RUNNING = 1, ERROR = 2 }
   enum Color { RED, GREEN, BLUE }   // 0, 1, 2

- ``const`` declares a compile-time integer constant, at top level or inside a function. It may be used in expressions, ``switch`` case labels, and array lengths (``u64[MAX_ITEMS]``).
- ``enum`` members are integer constants. An explicit ``= expression`` sets a value; the next member without one is the previous value plus one.
- Members are accessed as ``EnumName.MEMBER`` (``State.RUNNING``, ``Color.BLUE``).
- Constants are erased at compile time: they allocate no storage and emit no runtime code.

.. _5-variables-and-registers:

5. Variables and registers
--------------------------

.. _let:

``let``
~~~~~~~

.. code-block:: text

   let name: type = expression;
   let aggregate: StructType;      // zero-filled
   let array: T[N];                // zero-filled
   let p: Vec2 = Vec2 { x: 10, y: 20 };
   let nums: u64[4] = [1, 2, 3];   // last element is zero

- The initializer is mandatory for scalar locals. Struct and array locals may omit it (zero-filled) or use an aggregate literal.
- The declared type is recorded and used for endianness, pointer, field, and element behavior; it is not a strict type checker.
- Re-declaring the same name in an inner scope shadows the outer name.
- Re-declaring the same name in the same scope is allowed by the parser/analyzer; the later declaration wins for subsequent lookups.

.. _reg:

``reg``
~~~~~~~

.. code-block:: text

   reg rbx counter: u64 = 41;
   counter = counter + 1;

- Binds the variable to a physical x86-64 register instead of a stack slot.
- Supported register names: ``rax``, ``rbx``, ``rcx``, ``rdx``, ``rsi``, ``rdi``, ``r8``–``r15``.
- ``rbp`` and ``rsp`` are not accepted.
- The initializer is mandatory.
- Assignment updates the physical register directly.
- **Caution:** the backend uses ``rax``, ``rcx``, ``rdx``, ``r10``, and ``r11`` as scratch registers, and syscalls clobber ``rcx`` and ``r11``. Binding those registers can produce surprising interactions. ``examples/fib_bench.ess`` binds ``rbx``, ``r12``, ``r13``, ``r14``, and briefly ``rax``, and snapshots values before scratch-register use.

.. _6-statements:

6. Statements
-------------

.. _assignment:

Assignment
~~~~~~~~~~

.. code-block:: text

   name = expression;
   name.field = expression;
   name[index].field = expression;

The target must already be declared. Register-bound targets are written directly. Field stores write the field's natural width at its layout offset.

.. _indexed-store:

Indexed store
~~~~~~~~~~~~~

.. code-block:: text

   name[index] = expression;

``name`` must be a declared pointer, array, or integer variable. The address is ``name + index * element_size`` for pointers and arrays (element-scaled), where the element size is 1, 2, 4, 8, or the struct's byte size. A non-pointer integer base keeps a one-byte element. The store width is the element size, or the field width for ``name[index].field``. Byte order follows the pointer or field type. If the value is a **directly stored** ``bitpack(...)`` whose bitstruct has an explicit ``@endian``, that annotation overrides the pointer's order for that store. Storing the packed value through an intermediate ``let`` discards the annotation, because the intermediate variable is an ordinary ``u64``.

.. _blocks:

Blocks
~~~~~~

.. code-block:: text

   {
       let inner: u64 = 1;
   }

Blocks create a lexical scope. Local stack slots are released at the closing brace. Arena pointers declared inside become expired when the arena closes.

.. _if-else:

``if`` / ``else``
~~~~~~~~~~~~~~~~~

.. code-block:: text

   if (condition) {
       // then
   } else {
       // else
   }

- Parentheses around the condition are required.
- Braces are required.
- ``else`` must be followed by ``{``; use ``else { if (...) { ... } }`` instead of ``else if``.
- A comparison condition lowers to a direct conditional jump; any other expression is tested for zero/nonzero.
- Conditions are 64-bit integer comparisons; see the signedness note in `§11 <11-current-limitations_>`_.

.. _while:

``while``
~~~~~~~~~

.. code-block:: text

   while (condition) {
       // body
   }

- Parentheses and braces required.
- Re-evaluates the condition at the top of each iteration.
- No ``break``, ``continue``, ``for``, or ``loop``.

.. _switch:

``switch``
~~~~~~~~~~

.. code-block:: text

   switch (value) {
       case State.IDLE => {
           // ...
       }
       case 1 => {
           // ...
       }
       default => {
           // ...
       }
   }

- ``case`` labels must be compile-time integer constants: literals, ``const`` names, or ``enum`` members.
- Duplicate case values and a duplicate ``default`` are compile errors.
- Cases do not fall through; each case body ends the dispatch.
- ``=>`` and ``:`` are both accepted after a label.
- Supported by every native backend and by the bytecode VM.

.. _arena:

``arena``
~~~~~~~~~

.. code-block:: text

   arena 4096 {
       let buf: ptr<u8> = alloc(1024);
   }

Creates a fixed-capacity arena for the duration of the block. See `04-MEMORY-AND-ARENAS.md <04-MEMORY-AND-ARENAS.rst>`_.

.. _ret:

``ret``
~~~~~~~

.. code-block:: text

   ret expression;
   ret;

Returns a 64-bit value. The value is placed in ``rax``; the generated epilogue restores ``rsp``/``rbp`` and returns. ``ret;`` without an expression returns ``0`` and is convenient in procedures. A function that falls off the end implicitly returns ``0`` (the code generator appends ``mov rax, 0`` before the epilogue).

.. _assert:

``assert``
~~~~~~~~~~

.. code-block:: text

   assert(condition);

Evaluates the condition and, when it is zero, writes ``essc: assert failed: test "<description>", line <N>`` to stderr — ``essc: assert failed: line <N>`` outside a test block — and terminates the process with exit code ``1``. The message is fixed at compile time, so no runtime formatting is involved. The statement lowers to an ``if`` plus ``sys_write(2, ...)`` and ``sys_exit(1)``, which is why it works on every native target; see `§11 <11-current-limitations_>`_ for the bytecode backend.

.. _raw:

``raw``
~~~~~~~

.. code-block:: text

   raw {
       0b10010000,   // NOP
       0xCC          // INT3
   }

Emits each byte verbatim with ``db 0xNN``. Commas are optional. A trailing ``;`` is optional. Bytes must be in ``0..255``.

.. _opbin:

``opbin``
~~~~~~~~~

.. code-block:: text

   opbin nop;        // 0x90
   opbin int3;       // 0xCC
   opbin 0x90;       // numeric form

Named opcodes:

+----------+----------+
| Name     | Byte     |
+==========+==========+
| ``nop``  | ``0x90`` |
+----------+----------+
| ``int3`` | ``0xCC`` |
+----------+----------+
| ``hlt``  | ``0xF4`` |
+----------+----------+
| ``cli``  | ``0xFA`` |
+----------+----------+
| ``sti``  | ``0xFB`` |
+----------+----------+
| ``cld``  | ``0xFC`` |
+----------+----------+
| ``std``  | ``0xFD`` |
+----------+----------+
| ``ret``  | ``0xC3`` |
+----------+----------+

An unknown name is a parse error. A numeric byte is range-checked like a ``raw`` byte.

.. _asm:

``asm``
~~~~~~~

.. code-block:: text

   asm {
       "nop"
       "mov rax, rbx"
   }

Each string is emitted as one NASM line, indented by four spaces. Commas between strings are optional. A trailing ``;`` is optional. E// does not parse or validate the assembly; ``nasm`` does. Register names bound with ``reg`` are visible to inline assembly as their physical registers.

.. _7-expressions:

7. Expressions
--------------

.. _primary-expressions:

Primary expressions
~~~~~~~~~~~~~~~~~~~

.. code-block:: text

   42
   0xFF
   "text"
   name
   name[index]
   name.field
   name[index].field
   name(arguments)
   sizeof(type)
   sizeof(expression)
   move name
   alloc(1024)
   bitpack(Flags, 0b1010, 0b11)
   (arguments)

.. _operators-and-precedence:

Operators and precedence
~~~~~~~~~~~~~~~~~~~~~~~~

From **highest** to **lowest** binding:

+-------+-----------------------------------------+---------------+
| Level | Operators                               | Associativity |
+=======+=========================================+===============+
| 1     | primary, parentheses, calls             | —             |
+-------+-----------------------------------------+---------------+
| 2     | ``-`` ``!`` ``~`` (prefix)               | right         |
+-------+-----------------------------------------+---------------+
| 3     | ``*`` ``/`` ``%``                       | left          |
+-------+-----------------------------------------+---------------+
| 4     | ``+`` ``-``                             | left          |
+-------+-----------------------------------------+---------------+
| 5     | ``<<`` ``>>``                           | left          |
+-------+-----------------------------------------+---------------+
| 6     | ``&``                                   | left          |
+-------+-----------------------------------------+---------------+
| 7     | ``^``                                   | left          |
+-------+-----------------------------------------+---------------+
| 8     | ``\|``                                  | left          |
+-------+-----------------------------------------+---------------+
| 9     | ``==`` ``!=`` ``<`` ``<=`` ``>`` ``>=`` | left          |
+-------+-----------------------------------------+---------------+

Comparisons are ordinary binary operators returning ``0`` or ``1``. There is no short-circuit ``&&``/``||``.

The prefix operators are arithmetic negation (``-x``), logical NOT (``!x``, yielding ``0`` or ``1``), and bitwise NOT (``~x``).

.. _builtins:

Builtins
~~~~~~~~

Builtins are recognized by name and fixed arity. Calling a builtin with the wrong number of arguments is a compile-time error.

+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| Builtin                                                | Arity | Result                           | Usable as               |
+========================================================+=======+==================================+=========================+
| ``argc()``                                             | 0     | process argument count           | expression              |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``argv(i)``                                            | 1     | pointer to argument ``i``        | expression              |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_open(path, flags)``                              | 2     | fd, or negative error            | expression or statement |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_read(fd, buf, len)``                             | 3     | bytes read, or negative error    | expression or statement |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_close(fd)``                                      | 1     | 0 or negative error              | expression or statement |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_run(command)``                                   | 1     | shell exit status                | expression or statement |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_socket(domain, type, protocol)``                 | 3     | fd, or negative error            | expression              |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_bind(fd, addr, len)``                            | 3     | 0 or negative error              | expression              |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_listen(fd, backlog)``                            | 2     | 0 or negative error              | expression              |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_accept(fd, addr, addrlen)``                      | 3     | connection fd, or negative error | expression              |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``sys_setsockopt(fd, level, optname, optval, optlen)`` | 5     | 0 or negative error              | expression              |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+
| ``rdtsc()``                                            | 0     | timestamp counter                | expression              |
+--------------------------------------------------------+-------+----------------------------------+-------------------------+

Special statement-only forms:

.. code-block:: text

   sys_write(fd, ptr, len);   // 3 arguments, no result
   sys_exit(code);            // 1 argument, terminates with that exit code
   send_buffer(value);        // 1 argument, ownership sink, emits no code

``sys_write`` and ``sys_exit`` are **not** expression builtins; they can only be used as statements. ``sys_exit`` ends the process immediately with the given exit code (on bare-metal targets without an exit service it hangs, like ``main`` returning). The socket builtins, ``argc``, ``argv``, ``rdtsc``, and the file builtins are expression builtins. ``sys_open``, ``sys_read``, ``sys_close``, and ``sys_run`` may also be used in statement position; their result is then discarded.

Any other ``name(...)`` in statement position is resolved as a user-defined function call. If no function with that name exists, it is rejected as ``unknown function``. Calls to user functions are also valid expressions, as shown in `§1 <1-program-structure>`_.

Builtins are distinct from user functions: a builtin name always wins, and a user function cannot shadow one.

.. _8-scoping-and-shadowing:

8. Scoping and shadowing
------------------------

.. code-block:: text

   fn main() -> u64 {
       let x: u64 = 1;
       {
           let x: u64 = 2;   // shadows outer x
           sys_write(1, "inner\n", 6);
       }
       // outer x is visible again
       ret x;
   }

The analyzer searches symbols from the most recent declaration backwards. Slots from closed scopes are reused. Arena pointers are tracked by arena identity and are rejected after their arena closes.

.. _9-diagnostics:

9. Diagnostics
--------------

Errors are printed by ``essc`` as:

.. code-block:: text

   essc: <file>: <message>

where ``<message>`` usually begins with ``line N:``. Examples:

.. code-block:: text

   line 6: use of moved 'buf'
   line 6: arena pointer 'p' out of scope
   line 3: alloc outside arena
   line 12: function 'add' expects 2 argument(s), got 1
   line 1: unknown type 'f32'
   line 1: expected expression
   line 1: undeclared 'x'
   line 1: register 'rbp' is not available on target 'x86_64-linux'
   line 1: bitpack needs 4 values
   line 1: byte out of range
   line 2: unterminated block comment
   line 1: duplicate function 'main'
   line 1: no 'main' function

The analyzer intentionally does not diagnose unused variables, widening, raw addresses, or unreachable code.

.. _10-complete-example:

10. Complete example
--------------------

.. code-block:: text

   // Pack and unpack a big-endian header, then print its bytes.
   @endian(big)
   bitstruct Header {
       magic: u16;
       kind: u8;
       pad: 8;
   }

   fn main() -> u64 {
       arena 64 {
           let buf: ptr<u8> = alloc(8);

           // 0xBEEF in the high 16 bits, 0x2A next, 8 zero bits.
           let h: u64 = bitpack(Header, 0xBEEF, 0x2A);
           let out: ptr<be_u32> = buf;
           out[0] = h;

           sys_write(1, buf, 4);
       }
       ret 0;
   }

The bytes written are ``BE EF 2A 00`` on a little-endian host: the big-endian bitstruct places ``0xBEEF`` in the most significant bits, and the explicit ``be_u32`` pointer swaps the 32-bit value at the store boundary. Because ``h`` is an intermediate ``u64``, the bitstruct annotation is no longer attached at the store; with a plain ``ptr<u32>`` the bytes would be ``00 2A EF BE``. To carry the annotation through, store ``bitpack(...)`` directly: ``out[0] = bitpack(Header, 0xBEEF, 0x2A);``.

.. _11-current-limitations:

11. Current limitations
-----------------------

These are real behaviours of the current compiler, not bugs in the documentation:

1. **No ``&&`` or ``||``.** Use nested ``if`` or bitwise operators with 0/1 values.
2. **Signed comparisons, unsigned division.** Comparisons use ``setl``/``setg``; division/modulo use ``div`` (unsigned).
3. **No casts.** Type names guide width/endian only; values are not converted.
4. **No character literals, floats, or strings as first-class values.** A string is the address of its bytes.
5. **No ``break``/``continue``/``for``.**
6. **No ``else if``.** Use a nested block.
7. **No module system or globals.**
8. **Register bindings are physical and unsafe.** The backend does not preserve bound registers across helper calls. Prefer callee-saved registers (``rbx``, ``r12``–``r15``) for values that must survive syscalls.
9. **Aggregate operations are field/element based.** There are no aggregate initializers, whole-struct assignment, or struct return-by-value; use fields and elements.
10. **Bytecode backend is a subset.** It supports unary operators, ``sizeof``, straight-line user-function calls, and ``switch``, but no ``if``/``while``, so recursive calls cannot terminate there and ``assert`` (which lowers to ``if``) does not compile to bytecode; struct/array values and extern calls are rejected. See `11-EVM-BYTECODE.md <11-EVM-BYTECODE.rst>`_.

.. _12-next:

12. Next
--------

Memory and arenas are the foundation of every non-trivial E// program: `04-MEMORY-AND-ARENAS.md <04-MEMORY-AND-ARENAS.rst>`_.

.. _06-hardware-and-binary:

========================
06 — Hardware and Binary
========================

E// is designed to let source code specify exact machine behaviour. This chapter covers the four mechanisms: raw bytes, named/numeric opcodes, inline assembly, and physical register binding, followed by bit-exact packing.

.. _1-raw-exact-bytes:

1. ``raw`` — exact bytes
------------------------

.. code-block:: text

   fn main() -> u64 {
       raw {
           0b10010000,   // NOP
           0xCC          // INT3
       }
       ret 0;
   }

Generated assembly:

.. code-block:: nasm

   db 0x90
   db 0xCC

Rules:

- Each value is emitted with ``db 0xNN`` exactly where the statement appears in the instruction stream.
- Commas are optional between bytes.
- A trailing ``;`` is optional.
- Bytes must be in ``0..255``; the analyzer rejects anything else with ``line N: byte out of range``.
- Literals can be decimal, hex, or binary. Binary underscores are ignored by the lexer.
- ``raw`` bytes are not instructions the compiler understands. Execution begins at the first byte when control reaches that address. Placing arbitrary bytes in the middle of straight-line code will usually crash.

.. _2-opbin-named-or-numeric-opcodes:

2. ``opbin`` — named or numeric opcodes
---------------------------------------

.. code-block:: text

   opbin nop;     // 0x90
   opbin int3;    // 0xCC
   opbin hlt;     // 0xF4
   opbin 0xC3;    // ret

Named opcodes:

+----------+----------+-------------+
| Name     | Byte     | Instruction |
+==========+==========+=============+
| ``nop``  | ``0x90`` | NOP         |
+----------+----------+-------------+
| ``int3`` | ``0xCC`` | INT3        |
+----------+----------+-------------+
| ``hlt``  | ``0xF4`` | HLT         |
+----------+----------+-------------+
| ``cli``  | ``0xFA`` | CLI         |
+----------+----------+-------------+
| ``sti``  | ``0xFB`` | STI         |
+----------+----------+-------------+
| ``cld``  | ``0xFC`` | CLD         |
+----------+----------+-------------+
| ``std``  | ``0xFD`` | STD         |
+----------+----------+-------------+
| ``ret``  | ``0xC3`` | RET         |
+----------+----------+-------------+

``opbin`` parses to the same internal representation as a one-byte ``raw`` block. A numeric operand is range-checked like a raw byte. An unknown name is a parse error:

.. code-block:: console

   $ ./essc /tmp/bad_op.ess -o /tmp/bad_op
   essc: /tmp/bad_op.ess: line 2: unknown opcode 'syscall'

Privileged instructions (``hlt``, ``cli``, ``sti``) fault in user mode. They are useful in boot sectors, kernels, and freestanding code, not in a normal Linux process.

.. _3-asm-inline-nasm:

3. ``asm`` — inline NASM
------------------------

.. code-block:: text

   fn main() -> u64 {
       reg rbx value: u64 = 7;
       asm {
           "nop"
           "mov rax, rbx"
       }
       ret 0;
   }

Output:

.. code-block:: nasm

       nop
       mov rax, rbx

Rules:

- Each string is emitted as one line, prefixed with four spaces.
- Commas between strings are optional; a trailing ``;`` is optional.
- E// does not parse the assembly. ``nasm`` validates it.
- Labels, directives, and multiple instructions on one line are passed through as written. Be careful: a label defined inside ``asm`` shares the assembly namespace with the generated code.
- Bound registers are visible by their physical names. In the example above, ``rbx`` is the actual register holding ``value``.
- Inline assembly can clobber registers the compiler is using. The backend does not perform liveness analysis around ``asm`` statements.

.. _4-reg-physical-register-binding:

4. ``reg`` — physical register binding
--------------------------------------

.. code-block:: text

   fn main() -> u64 {
       reg rbx counter: u64 = 41;
       counter = counter + 1;      // rbx = 42
       ret counter;
   }

Generated code:

.. code-block:: nasm

   mov rbx, 41
   mov rax, rbx
   push rax
   mov rax, 1
   mov r11, rax
   pop rax
   add rax, r11
   mov rbx, rax

Semantics:

- ``reg <name> var: type = init;`` declares a variable whose storage is the named register.
- Supported names: ``rax``, ``rbx``, ``rcx``, ``rdx``, ``rsi``, ``rdi``, ``r8``–``r15``.
- ``rbp`` and ``rsp`` are rejected.
- The initializer is mandatory.
- Reads and writes use the register directly; no stack slot is allocated.
- The variable still participates in lexical scoping and shadowing in the analyzer.

.. _register-hazards:

Register hazards
~~~~~~~~~~~~~~~~

The code generator uses these registers as scratch:

+------------------+----------------------------------------------------------+
| Register         | Used for                                                 |
+==================+==========================================================+
| ``rax``          | expression result, builtin return value                  |
+------------------+----------------------------------------------------------+
| ``rcx``          | shift counts, division setup, syscall clobber            |
+------------------+----------------------------------------------------------+
| ``rdx``          | index temporaries, division remainder, syscall arguments |
+------------------+----------------------------------------------------------+
| ``r10``          | indexed-store address temporary                          |
+------------------+----------------------------------------------------------+
| ``r11``          | binary right operand, comparison temporary               |
+------------------+----------------------------------------------------------+
| ``rsi``, ``rdi`` | first two syscall/helper arguments                       |
+------------------+----------------------------------------------------------+
| ``r8``, ``r9``   | syscall arguments in some helpers                        |
+------------------+----------------------------------------------------------+

``syscall`` itself clobbers ``rcx`` and ``r11``. Helper calls (``ess_sys_write``, ``ess_arena_create``, etc.) use the standard argument registers and leave other registers alone unless their implementation says otherwise.

Practical guidance:

- Use ``rbx`` and ``r12``–``r15`` for values that must survive helper calls. These are callee-saved by the Linux syscall ABI.
- Do not bind ``rcx`` or ``r11`` and expect the value to survive a syscall.
- Avoid binding ``rax``, ``rdx``, ``rsi``, ``rdi``, ``r8``, ``r9``, ``r10`` for long-lived values.
- If you must bind ``rax``, snapshot the value into a normal variable before calling a helper.

``examples/fib_bench.ess`` follows this pattern:

.. code-block:: text

   reg rbx lo: u64 = 0;
   reg r12 hi: u64 = 1;
   reg r13 i: u64 = 0;
   reg r14 tmp: u64 = 0;

   let t0: u64 = rdtsc();
   while (i < n) {
       tmp = lo + hi;
       lo = hi;
       hi = tmp;
       i = i + 1;
   }

``lo``, ``hi``, ``i``, and ``tmp`` live in callee-saved registers for the whole hot loop. The result is then moved with inline assembly and snapshotted:

.. code-block:: text

   reg rax result: u64 = 0;
   asm {
       "mov rax, rbx"
   }
   let fib: u64 = result;

.. _5-bitstruct-fixed-bit-layouts:

5. ``bitstruct`` — fixed bit layouts
------------------------------------

.. code-block:: text

   bitstruct Flags {
       low: u4;
       pad: 4;    // zero-filled padding
       high: u4;
   }

   fn main() -> u64 {
       let narrow: bin<4> = 0b1010;
       let v: u64 = bitpack(Flags, narrow, 0b11);
       ret v;
   }

Layout:

+------+----------+------------+
| Bits | Field    | Value      |
+======+==========+============+
| 0–3  | ``low``  | ``0b1010`` |
+------+----------+------------+
| 4–7  | ``pad``  | ``0``      |
+------+----------+------------+
| 8–11 | ``high`` | ``0b0011`` |
+------+----------+------------+

For an unannotated bitstruct, the default is little-endian, so ``low`` occupies the least significant bits. The packed value is ``0x30A``.

.. _big-endian-layouts:

Big-endian layouts
~~~~~~~~~~~~~~~~~~

.. code-block:: text

   @endian(big)
   bitstruct BigMagic {
       b0: u8;
       b1: u8;
       b2: u8;
       b3: u8;
   }

   let v: u64 = bitpack(BigMagic, 0x7F, 0x45, 0x4C, 0x46);
   // v == 0x7F454C46

With ``@endian(big)``, the first field occupies the **most significant** bits. With ``@endian(little)``, the first field occupies the **least significant** bits.

.. code-block:: text

   @endian(little)
   bitstruct LittleMagic {
       l0: u8;
       l1: u8;
       l2: u8;
       l3: u8;
   }

   let v: u64 = bitpack(LittleMagic, 0x7F, 0x45, 0x4C, 0x46);
   // v == 0x464C457F

.. _fields-and-padding:

Fields and padding
~~~~~~~~~~~~~~~~~~

- A field type contributes only its width; per-field ``be_*``/``le_*`` annotations do not change the layout.
- ``pad: N;`` inserts ``N`` zero bits. Padding does not consume a ``bitpack`` argument.
- The total width must be 1–64 bits **at the point of use**.
- ``bitpack`` requires exactly as many values as there are non-padding fields:

  .. code-block:: console

     essc: file.ess: line 4: bitpack needs 4 values

- Each value is masked to the field width, so high bits are discarded.
- ``bitpack`` arguments are parsed as **primary** expressions. Wrap arithmetic in parentheses:

  .. code-block:: text

     let v: u64 = bitpack(Flags, (x + 1), 0b11);

.. _generated-packing-code:

Generated packing code
~~~~~~~~~~~~~~~~~~~~~~

For the ``Flags`` example, the backend emits:

.. code-block:: nasm

   mov rax, 0
   push rax
   mov r11, [rbp-16]      ; narrow
   mov rdx, 0xF
   and r11, rdx
   pop rax
   or rax, r11
   push rax
   mov r11, 3
   mov rdx, 0xF
   and r11, rdx
   shl r11, 8
   pop rax
   or rax, r11

This is the entire mechanism: mask, shift, OR. There is no runtime bitfield library.

.. _6-exact-byte-verification:

6. Exact-byte verification
--------------------------

``examples/hw_test.ess`` combines all of the above and writes the packed 16-bit value followed by ``ok\n``:

.. code-block:: text

   bitstruct Flags {
       low: u4;
       pad: 4;
       high: u4;
   }

   fn main() -> u64 {
       reg rbx counter: u64 = 41;
       counter = counter + 1;

       let flags: u8 = 0b1011_0010;
       let narrow: bin<4> = 0b1010;
       let tiny: u1 = 1;
       let wide: u63 = 7;

       arena 32 {
           let packed: ptr<u16> = alloc(2);
           packed[0] = bitpack(Flags, narrow, 0b11);
           sys_write(1, packed, 2);
       }

       opbin nop;
       raw {
           0b10010000,
           0x90
       }
       asm {
           "nop"
           "mov rax, rbx"
       }

       sys_write(1, "ok\n", 3);
       ret 0;
   }

Verified output:

.. code-block:: console

   $ ./essc examples/hw_test.ess -o build/hw_test
   $ ./build/hw_test | od -An -tx1
    0a 03 6f 6b 0a

The first two bytes are ``0x30A`` in little-endian memory order: ``0A 03``. The rest is ``ok\n``. The register add, raw opcodes, and inline assembly do not perturb the bytes.

.. _7-bitstructs-versus-memory-layouts:

7. Bitstructs versus memory layouts
-----------------------------------

A ``bitstruct`` is **not** a C struct. It does not describe a memory layout with offsets, and you cannot declare ``let h: NetHeader``. It is a compile-time recipe for packing fields into a single integer up to 64 bits.

To place the packed value in memory, store it through a pointer:

.. code-block:: text

   arena 64 {
       let buf: ptr<u8> = alloc(4);
       let out: ptr<be_u32> = buf;
       out[0] = bitpack(BigMagic, 0x7F, 0x45, 0x4C, 0x46);
       sys_write(1, buf, 4);
   }

This writes ``7F 45 4C 46``. The ``be_u32`` pointer supplies the byte order at the store boundary. If the bitstruct itself has an explicit ``@endian``, and you store ``bitpack(...)`` directly, that annotation also drives the store. See `07-ENDIANNESS.md <07-ENDIANNESS.rst>`_ for the full decision table.

.. _8-safety-notes:

8. Safety notes
---------------

- ``raw`` and ``opbin`` are not validated as instructions, only as byte values.
- ``asm`` is not validated at all by E//.
- Privileged instructions fault in user mode.
- Writing bytes into the instruction stream and then falling into them is legal but depends on exact placement relative to compiler-generated code.
- Bit-packing is safe and deterministic; raw instruction emission is not.
- The bytecode backend treats ``raw``/``asm`` as ``NOP`` and does not execute machine bytes. See `11-EVM-BYTECODE.md <11-EVM-BYTECODE.rst>`_.

.. _9-next:

9. Next
-------

Byte order is a first-class part of the type system. Continue with `07-ENDIANNESS.md <07-ENDIANNESS.rst>`_.

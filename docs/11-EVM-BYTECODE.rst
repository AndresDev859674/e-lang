.. _11-e-vm-and-bytecode:

=======================
11 — E//VM and Bytecode
=======================

``essc`` can compile a subset of E// to a portable bytecode file (``.essb``) and run it with either ``essc --vm`` or the standalone ``essvm``. The VM is intentionally small: a slot-based interpreter with no JIT, no OS-level sandbox, and no object model.

.. _1-commands:

1. Commands
-----------

.. code-block:: console

   $ ./essc --vm examples/vm_test.ess
   VM OK
   *VM OK

   $ ./essc --emit-bytecode -o build/vm_test.essb examples/vm_test.ess
   $ ./essvm build/vm_test.essb
   VM OK
   *VM OK

- ``--vm`` compiles to bytecode in memory and runs it. The process exit status is the value returned by ``main``.
- ``--emit-bytecode`` writes ``<output>.essb`` (or the path given with ``-o``) and does not assemble native code.
- If both flags are present, the bytecode is written and then run.
- ``essvm <file.essb>`` loads and runs a saved file.

The bytecode backend is a separate code generator (``src/codegen_bytecode.c``). It consumes the same analyzed ``Program`` as the native backend, so slot numbers and ownership checks are already resolved.

.. _2-what-the-bytecode-backend-supports:

2. What the bytecode backend supports
-------------------------------------

Supported statements:

+-----------------------------+----------------------------------------------+
| Statement                   | Bytecode                                     |
+=============================+==============================================+
| ``let``                     | expression into the variable's slot          |
+-----------------------------+----------------------------------------------+
| ``reg``                     | expression into a register slot              |
+-----------------------------+----------------------------------------------+
| assignment                  | expression into the target slot              |
+-----------------------------+----------------------------------------------+
| ``name[index] = expr``      | ``OP_INDEX_STORE``                           |
+-----------------------------+----------------------------------------------+
| ``sys_write(fd, buf, len)`` | ``OP_WRITE``                                 |
+-----------------------------+----------------------------------------------+
| ``sys_exit(code)``          | ``OP_RET`` (ends the program)                |
+-----------------------------+----------------------------------------------+
| ``send_buffer(x)``          | ``OP_NOP`` (ownership marker)                |
+-----------------------------+----------------------------------------------+
| ``ret expr``                | ``OP_RET``                                   |
+-----------------------------+----------------------------------------------+
| ``{ ... }``                 | statements in order                          |
+-----------------------------+----------------------------------------------+
| ``arena N { ... }``         | ``OP_ARENA_BEGIN`` / body / ``OP_ARENA_END`` |
+-----------------------------+----------------------------------------------+
| ``raw``, ``opbin``, ``asm`` | ``OP_NOP``                                   |
+-----------------------------+----------------------------------------------+
| ``if``, ``while``           | **rejected**                                 |
+-----------------------------+----------------------------------------------+

Supported expressions:

+-----------------------+---------------------------------------------+
| Expression            | Bytecode                                    |
+=======================+=============================================+
| integer literal       | ``OP_CONST``                                |
+-----------------------+---------------------------------------------+
| string literal        | ``OP_STR``                                  |
+-----------------------+---------------------------------------------+
| identifier / ``move`` | ``OP_MOV``                                  |
+-----------------------+---------------------------------------------+
| ``name[index]``       | ``OP_INDEX_LOAD``                           |
+-----------------------+---------------------------------------------+
| ``alloc(size)``       | ``OP_ALLOC``                                |
+-----------------------+---------------------------------------------+
| ``a + b``, ``a - b``  | ``OP_ADD``, ``OP_SUB``                      |
+-----------------------+---------------------------------------------+
| ``bitpack(...)``      | ``AND_IMM`` / ``SHL_IMM`` / ``OR`` sequence |
+-----------------------+---------------------------------------------+
| builtins              | **rejected**                                |
+-----------------------+---------------------------------------------+

Rejected with a one-line diagnostic:

.. code-block:: console

   $ ./essc --emit-bytecode -o /tmp/x.essb /tmp/mul.ess
   essc: bytecode: operator not supported

   $ ./essc --emit-bytecode -o /tmp/x.essb /tmp/if.ess
   essc: bytecode: control flow not supported

   $ ./essc --emit-bytecode -o /tmp/x.essb /tmp/argc.ess
   essc: bytecode: builtin 'argc' not supported

   $ ./essc --emit-bytecode -o /tmp/x.essb /tmp/open.ess
   essc: bytecode: builtin 'sys_open' not supported

Statement calls other than ``sys_write``, ``sys_exit``, and ``send_buffer`` are also rejected:

.. code-block:: console

   essc: bytecode: call 'sys_close' not supported

Because ``if`` and ``while`` are rejected, and because comparisons are binary expressions, the bytecode subset is essentially straight-line code. There is no branching, no loop, and no conditional write. ``examples/vm_test.ess`` and ``examples/endian_vm_test.ess`` are written specifically to fit this subset.

.. _3-slot-layout:

3. Slot layout
--------------

The VM has a fixed array of 256 64-bit slots. Allocation is static:

+--------------+-------+-----------------------------------+
| Range        | Count | Purpose                           |
+==============+=======+===================================+
| ``0..127``   | 128   | analyzer-assigned locals          |
+--------------+-------+-----------------------------------+
| ``128..167`` | 40    | register bindings (``reg`` names) |
+--------------+-------+-----------------------------------+
| ``168..247`` | 80    | expression temporaries            |
+--------------+-------+-----------------------------------+
| ``248..255`` | 8     | unused                            |
+--------------+-------+-----------------------------------+

The bytecode generator tracks a temporary stack (``tmp_top``) and frees temporaries in LIFO order. It does not reuse arbitrary free slots; a deeply nested expression can exhaust the 80 temporaries:

.. code-block:: console

   essc: too many bytecode temporaries

Register bindings are assigned on first use by name, up to 40 distinct names. They are slots in the VM, not physical registers.

The native backend has no fixed 256-slot table; this is a VM-only layout.

.. _4-file-format:

4. File format
--------------

The ``.essb`` file is a raw binary stream, not an ELF or an archive. All multi-byte fields are written in host byte order with ``fwrite``; on x86-64 that is little-endian. The format is not endian-neutral.

.. code-block:: text

   offset  size             field
   0       4                magic "ESSB"
   4       4                version = 1 (unsigned int)
   8       8                instruction count (unsigned long long)
   16      count * 33       instructions
   16+33n  8                string count (unsigned long long)
   ...     8 + length       each string: length, then bytes

Each instruction is:

.. code-block:: text

   1 byte   opcode
   8 bytes  operand a (long long)
   8 bytes  operand b
   8 bytes  operand c
   8 bytes  operand d

That is 33 bytes per instruction, with no padding. There is no checksum, no relocation table, no symbol table, and no metadata beyond the version, instruction count, and string table.

Example: the file for

.. code-block:: text

   fn main() -> u64 {
       let x: u64 = 7;
       sys_write(1, "x\n", 2);
       ret x;
   }

starts with:

.. code-block:: text

   45 53 53 42   "ESSB"
   01 00 00 00   version 1
   08 00 00 00 00 00 00 00   eight instructions

Decoded instructions:

+-----+-----------+-----+-----+-----+-----+
| #   | Opcode    | a   | b   | c   | d   |
+=====+===========+=====+=====+=====+=====+
| 0   | ``CONST`` | 7   | 0   | 0   | 0   |
+-----+-----------+-----+-----+-----+-----+
| 1   | ``CONST`` | 1   | 168 | 0   | 0   |
+-----+-----------+-----+-----+-----+-----+
| 2   | ``STR``   | 0   | 169 | 0   | 0   |
+-----+-----------+-----+-----+-----+-----+
| 3   | ``CONST`` | 2   | 170 | 0   | 0   |
+-----+-----------+-----+-----+-----+-----+
| 4   | ``WRITE`` | 168 | 169 | 170 | 0   |
+-----+-----------+-----+-----+-----+-----+
| 5   | ``MOV``   | 0   | 168 | 0   | 0   |
+-----+-----------+-----+-----+-----+-----+
| 6   | ``RET``   | 168 | 0   | 0   | 0   |
+-----+-----------+-----+-----+-----+-----+
| 7   | ``HALT``  | 0   | 0   | 0   | 0   |
+-----+-----------+-----+-----+-----+-----+

The string table contains one entry: length ``2``, bytes ``x\n``.

The reader rejects:

- a bad magic or version (``not an E// bytecode file``),
- an instruction count above ``1 << 20`` (``invalid bytecode size``),
- a string count above ``1 << 20`` (``invalid string table``),
- a string length above ``1 << 30`` (``invalid string literal``),
- truncated instructions or strings.

It does not validate opcodes at load time. An unknown opcode is reported by the interpreter:

.. code-block:: console

   essvm: unknown VM opcode 99

.. _5-opcode-reference:

5. Opcode reference
-------------------

``a``, ``b``, ``c``, and ``d`` are signed 64-bit operands, usually slot indices. ``imm`` means an immediate value. All arithmetic is 64-bit two's complement.

+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| Opcode             | Value | Operands                                                     | Effect                                                |
+====================+=======+==============================================================+=======================================================+
| ``OP_NOP``         | 0     | —                                                            | do nothing                                            |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_CONST``       | 1     | ``a=imm``, ``b=dst``                                         | ``slot[b] = a``                                       |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_MOV``         | 2     | ``a=src``, ``b=dst``                                         | ``slot[b] = slot[a]``                                 |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_ADD``         | 3     | ``a=lhs``, ``b=rhs``, ``c=dst``                              | ``slot[c] = slot[a] + slot[b]``                       |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_SUB``         | 4     | ``a=lhs``, ``b=rhs``, ``c=dst``                              | ``slot[c] = slot[a] - slot[b]``                       |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_STR``         | 5     | ``a=string id``, ``b=dst``                                   | ``slot[b] = address of string``                       |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_ALLOC``       | 6     | ``a=base slot``, ``b=used slot``, ``c=size slot``, ``d=dst`` | bump-allocate, store pointer in ``d``                 |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_INDEX_LOAD``  | 7     | ``a=base``, ``b=index``, ``c=±elem size``, ``d=dst``         | load from ``base + index * size``                     |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_INDEX_STORE`` | 8     | ``a=base``, ``b=index``, ``c=±elem size``, ``d=value``       | store to ``base + index * size``                      |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_ARENA_BEGIN`` | 9     | ``a=base``, ``b=used``, ``c=capacity``                       | ``malloc(capacity)``, ``used = 0``                    |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_ARENA_END``   | 10    | ``a=base``, ``b=used``                                       | ``free(base)``, zero both slots                       |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_AND_IMM``     | 11    | ``a=src``, ``b=mask``, ``c=dst``                             | ``slot[c] = slot[a] & b``                             |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_SHL_IMM``     | 12    | ``a=src``, ``b=shift``, ``c=dst``                            | ``slot[c] = slot[a] << b`` (0 if ``b`` outside 0..63) |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_OR``          | 13    | ``a=lhs``, ``b=rhs``, ``c=dst``                              | ``slot[c] = slot[a] \| slot[b]``                      |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_WRITE``       | 14    | ``a=fd slot``, ``b=ptr slot``, ``c=len slot``                | write bytes to stdout/stderr                          |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_RET``         | 15    | ``a=exit-code slot``                                         | set exit code, stop                                   |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+
| ``OP_HALT``        | 16    | —                                                            | stop with current exit code                           |
+--------------------+-------+--------------------------------------------------------------+-------------------------------------------------------+

Operand checks: every slot index passed to ``slot_ptr()`` must be in ``0..255``; out-of-range access is a runtime error:

.. code-block:: console

   essvm: VM slot 300 out of range

``OP_STR`` checks the string id. Strings are stored in the ``Bytecode`` object; ``OP_STR`` writes the host address into a slot.

.. _6-indexing-endianness-and-arenas:

6. Indexing, endianness, and arenas
-----------------------------------

.. _index-scaling:

Index scaling
~~~~~~~~~~~~~

The VM computes:

.. code-block:: c

   addr = (unsigned char *)slot[a] + slot[b] * size;

This is **element-scaled**, unlike the native backend's byte-addressed indexing. For ``ptr<u8>``, ``size == 1``, so the two backends agree. For wider pointers they do not:

.. code-block:: text

   arena 64 {
       let buf: ptr<u32> = alloc(16);
       buf[0] = 0x11223344;
       buf[1] = 0x55667788;
       sys_write(1, buf, 8);
   }

.. code-block:: console

   $ ./essc /tmp/vmidx2.ess -o /tmp/vmidx2 && /tmp/vmidx2 | od -An -tx1
    44 88 77 66 55 00 00 00
   $ ./essc --vm /tmp/vmidx2.ess | od -An -tx1
    44 33 22 11 88 77 66 55

The native store of ``buf[1]`` lands at ``base + 1``, overwriting three bytes of the first value; the VM store lands at ``base + 4``. Use ``ptr<u8>`` plus explicit byte offsets, or index only ``0``, when a program must produce identical bytes on both backends.

.. _byte-order:

Byte order
~~~~~~~~~~

The sign of ``c`` encodes byte order for ``OP_INDEX_LOAD`` and ``OP_INDEX_STORE``:

- positive ``c``: element size in host (little) order,
- negative ``c``: element size in big-endian order.

``OP_INDEX_STORE`` with ``c == -4`` swaps the value before storing; ``OP_INDEX_LOAD`` with ``c == -4`` swaps after loading. Sizes must be 1, 2, 4, or 8.

The VM does **not** reproduce native scalar slot representation. A scalar ``be_u32`` is stored as an ordinary 64-bit value; only typed pointer accesses apply byte order. Native code swaps scalar values at every slot load and store. See `07-ENDIANNESS.md <07-ENDIANNESS.rst>`_.

.. _arenas:

Arenas
~~~~~~

``OP_ARENA_BEGIN`` uses ``malloc(capacity)``, not ``mmap``. ``OP_ARENA_END`` uses ``free``. The bump rule matches native:

.. code-block:: c

   if (size < 0 || used < 0 || used + size > capacity) {
       *exit_code = 1;
       return 1;
   }

Overflow exits with status 1 without a message, matching native ``ess_arena_overflow``'s ``exit(1)``. A zero-capacity arena is accepted by the VM (``base = 0``), whereas native ``mmap(0, ...)`` fails and exits 1; avoid zero-sized arenas if you need identical behavior.

The VM does not bounds-check individual indexed accesses, just like native code. A bad address is a host segfault.

.. _7-op-write:

7. ``OP_WRITE``
---------------

``OP_WRITE`` is not a Linux ``write`` syscall. It reads the fd value and only handles stdout and stderr:

.. code-block:: c

   if (fd == 1 || fd == 2) {
       stream = fd == 1 ? stdout : stderr;
       fwrite(text, 1, length, stream);
       fflush(stream);
   }

Consequences:

- Writes to any other fd are silently ignored.
- There is no ``sys_open``, ``sys_read``, ``sys_close``, or ``sys_run`` in the VM. File I/O, process spawning, and sockets are native-only.
- Output is buffered through stdio and flushed after each ``OP_WRITE``, so ordering between stdout and stderr follows the host's streams, not identical syscall semantics.
- ``sys_write`` is the only call statement supported. Its three arguments are evaluated into temporaries and passed by slot.

.. _8-runtime-behavior:

8. Runtime behavior
-------------------

``vm_run()`` is a ``for (;;)`` loop over ``bc->code``:

1. Read the instruction at ``pc``.
2. Decode operands as slot indices or immediates.
3. Execute.
4. ``OP_RET`` stores the exit code and returns success.
5. ``OP_HALT`` returns success with the current exit code.
6. Running past the last instruction is an implicit halt with exit code 0.

The compiled ``main`` body is followed by an ``OP_HALT``, so a source ``ret`` normally wins. If ``main`` has no ``ret``, the halt exits 0.

``essc --vm`` returns the VM's exit code as its own process status. ``essvm`` does the same:

.. code-block:: console

   $ ./essc --vm /tmp/vmret.ess; echo $?
   x
   7

   $ ./essvm /tmp/vmret.essb; echo $?
   x
   7

Runtime errors (bad slot, bad string id, unknown opcode, write failure, an index outside a live arena, or a write buffer outside an arena/string literal) print ``essvm: ...`` or ``essc: ...`` and exit 1. Arena overflow is not an error path; it sets exit code 1 and returns success from ``vm_run``.

.. _9-design-boundaries:

9. Design boundaries
--------------------

The VM is a portability demonstrator, not a production runtime:

- **No control flow.** ``if``/``while`` are compile errors, so programs cannot branch.
- **No comparisons or most arithmetic.** Only ``+`` and ``-``; no ``*``, ``/``, ``%``, shifts, bitwise operators, or comparisons.
- **No builtins.** ``argc``, ``argv``, ``rdtsc``, file I/O, sockets, and ``sys_run`` are unavailable.
- **No raw machine code.** ``raw``, ``opbin``, and ``asm`` become ``OP_NOP``. Machine bytes cannot be interpreted portably.
- **Bounded interpreter, not a privilege sandbox.** Slot indices are range-checked, indexed loads must fall inside a live arena or a string literal, indexed stores must fall inside a live arena, and ``sys_write`` buffers must fall inside a live arena or a string literal. The VM still runs in the caller's process and does not limit arena sizes, CPU time, or output volume.
- **Host-native format.** ``.essb`` is little-endian on x86-64; it is not a cross-endian interchange format.
- **No version migration.** Version 1 is the only accepted version.
- **No separate linker.** All strings and code are in one file.

These limits are enforced by ``codegen_bytecode.c``; they are not runtime failures. If a program compiles to ``.essb``, it is within the subset.

.. _10-why-keep-it:

10. Why keep it?
----------------

Even with those limits, the bytecode path is useful:

- It provides a second, independent execution model for the same analyzer and AST.
- It verifies that slot allocation, arena lifetime, string handling, bitpacking, and typed byte order are not tied to x86-64 codegen.
- It gives a portable artifact for environments where running ``nasm``/``ld`` is undesirable.
- It is small enough to audit: the reader/writer is about 200 lines and the interpreter about 280.

The Bytecode tests compile ``examples/vm_test.ess`` both ways and compare output byte-for-byte. The Endian tests do the same for ``examples/endian_vm_test.ess``:

.. code-block:: console

   $ ./essc --vm examples/endian_vm_test.ess | od -An -tx1 | tr -d ' \n'
   1122334444332211
   $ ./essc --emit-bytecode -o build/endian_vm.essb examples/endian_vm_test.ess
   $ ./essvm build/endian_vm.essb | od -An -tx1 | tr -d ' \n'
   1122334444332211

.. _11-next:

11. Next
--------

Platform isolation and adding a new target are covered in `12-PORTING-GUIDE.md <12-PORTING-GUIDE.rst>`_.

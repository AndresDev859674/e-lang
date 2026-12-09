.. _07-endianness:

===============
07 — Endianness
===============

Byte order in E// is not a library convention. It is part of the type, the pointer, and the bitstruct annotation, and it lowers to single hardware instructions.

.. _1-the-default:

1. The default
--------------

The program default is **little-endian**:

.. code-block:: text

   let p: ptr<u16> = buf;
   p[0] = 0x1234;      // bytes: 34 12

Change the default for unannotated multi-byte values with the CLI flag:

.. code-block:: console

   $ ./essc --endian=big examples/endian_test.ess -o build/endian_test_be
   $ ./essc --endian little examples/endian_test.ess -o build/endian_test_le

The flag affects:

- plain scalar types wider than 8 bits (``u16``, ``u32``, ``u64``, ``u12``, …),
- plain pointer targets (``ptr<u16>``, ``ptr<u32>``, ``ptr<u64>``),
- unannotated bitstructs.

It does **not** affect:

- ``u8``, ``u1``…``u8``, ``bin<N>`` values of 8 bits or fewer,
- explicit ``be_*`` or ``le_*`` types,
- bitstructs with their own ``@endian(...)``.

.. _2-explicit-scalar-types:

2. Explicit scalar types
------------------------

.. code-block:: text

   let a: be_u16 = 0x1234;
   let b: le_u16 = 0x1234;
   let c: u16 = 0x1234;

A scalar keeps its logical numeric value. The backend stores the declared byte order in the stack slot and swaps it back on every load. On a little-endian host, a ``be_u32`` scalar produces:

.. code-block:: nasm

   mov rax, 287454020      ; 0x11223344
   bswap eax
   mov [rbp-120], rax      ; slot holds big-endian representation
   ...
   mov rax, [rbp-120]
   bswap eax               ; logical value restored

The value in the slot is in the declared order, but the value your program sees is always ``0x11223344``. This is why ``scalar_be + 1`` works as expected in ``examples/endian_test.ess``.

Width handling:

+----------------+-----------+---------------+
| Declared width | Swap size | Instruction   |
+================+===========+===============+
| 1–8            | none      | —             |
+----------------+-----------+---------------+
| 9–16           | 2 bytes   | ``rol ax, 8`` |
+----------------+-----------+---------------+
| 17–32          | 4 bytes   | ``bswap eax`` |
+----------------+-----------+---------------+
| 33–64          | 8 bytes   | ``bswap rax`` |
+----------------+-----------+---------------+

The compiler swaps by storage width, not by declared bit count. A ``u12`` is treated as two bytes; its unused high bits are not preserved by the swap.

.. _3-explicit-pointer-types:

3. Explicit pointer types
-------------------------

.. code-block:: text

   arena 64 {
       let mem: ptr<u8> = alloc(16);

       let b16: ptr<be_u16> = mem;
       b16[0] = 0x1234;        // bytes at mem: 12 34

       let l16: ptr<le_u16> = mem + 2;
       l16[0] = 0x1234;        // bytes at mem+2: 34 12
   }

Generated code for the big-endian store:

.. code-block:: nasm

   mov r10, 0
   mov rax, 4660          ; 0x1234
   rol ax, 8
   mov rdx, [rbp-40]
   add rdx, r10
   mov [rdx], ax

Generated code for a big-endian 32-bit store:

.. code-block:: nasm

   mov r10, 0
   mov rax, 287454020     ; 0x11223344
   bswap eax
   mov rdx, [rbp-56]
   add rdx, r10
   mov [rdx], eax

And for a 64-bit store:

.. code-block:: nasm

   mov r10, 0
   mov rax, 1234605616436508552   ; 0x1122334455667788
   bswap rax
   mov rdx, [rbp-72]
   add rdx, r10
   mov [rdx], rax

Loads perform the inverse swap. The pointer's element size determines the access width. In the **native backend**, indexing remains a **byte offset** (see `03-SYNTAX-AND-TYPES.md <03-SYNTAX-AND-TYPES.rst#4-types>`_); in the bytecode VM the index is scaled by the element size. In practice, advance a typed pointer by the element size in both:

.. code-block:: text

   let b32: ptr<be_u32> = mem + 4;
   b32[0] = 0x11223344;    // writes at mem + 4, four bytes

.. _4-endian-bitstructs:

4. ``@endian`` bitstructs
-------------------------

.. code-block:: text

   @endian(big)
   bitstruct BigMagic {
       b0: u8;
       b1: u8;
       b2: u8;
       b3: u8;
   }

   @endian(little)
   bitstruct LittleMagic {
       l0: u8;
       l1: u8;
       l2: u8;
       l3: u8;
   }

Packing:

.. code-block:: text

   let big: u64 = bitpack(BigMagic, 0x7F, 0x45, 0x4C, 0x46);
   // big == 0x7F454C46

   let little: u64 = bitpack(LittleMagic, 0x7F, 0x45, 0x4C, 0x46);
   // little == 0x464C457F

With ``@endian(big)``, the first field occupies the most significant bits. With ``@endian(little)``, it occupies the least significant bits. Padding is always zero.

.. _which-byte-order-applies-to-a-store:

Which byte order applies to a store?
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

There are two cases:

**Case A — direct bitpack store:**

.. code-block:: text

   let words: ptr<u32> = mem;
   words[0] = bitpack(BigMagic, 0x7F, 0x45, 0x4C, 0x46);

The analyzer attaches the bitstruct's explicit ``@endian`` to the store. The bytes are big-endian (``7F 45 4C 46``) even though ``words`` is an unannotated ``ptr<u32>``.

**Case B — intermediate variable:**

.. code-block:: text

   let value: u64 = bitpack(BigMagic, 0x7F, 0x45, 0x4C, 0x46);
   let words: ptr<u32> = mem;
   words[0] = value;

The annotation is lost with the intermediate ``u64``. The store follows the pointer type. Use ``ptr<be_u32>`` (or store the bitpack directly) to keep big-endian bytes.

This distinction is verified by ``examples/endian_test.ess``:

.. code-block:: text

   // Direct store: annotation drives the bytes.
   let bigwords: ptr<u32> = mem + 32;
   bigwords[0] = bitpack(BigMagic, 0x7F, 0x45, 0x4C, 0x46);

   // Both produce 7f 45 4c 46 because the bitstruct endian is explicit.
   sys_write(1, "big bitstruct ok: 7f 45 4c 46\n", 30);

.. _5-verified-native-output:

5. Verified native output
-------------------------

Default build:

.. code-block:: console

   $ ./essc examples/endian_test.ess -o build/endian_test
   $ ./build/endian_test
   be_u16 ok: 12 34
   le_u16 ok: 34 12
   be_u32 ok: 11 22 33 44
   le_u32 ok: 44 33 22 11
   be_u64 ok: 11 22 33 44 55 66 77 88
   le_u64 ok: 88 77 66 55 44 33 22 11
   big bitstruct ok: 7f 45 4c 46
   little bitstruct ok: 7f 45 4c 46
   scalar endian types ok
   native u16: little (34 12)
   endian test passed

Big-endian default:

.. code-block:: console

   $ ./essc --endian=big examples/endian_test.ess -o build/endian_test_be
   $ ./build/endian_test_be
   be_u16 ok: 12 34
   le_u16 ok: 34 12
   be_u32 ok: 11 22 33 44
   le_u32 ok: 44 33 22 11
   be_u64 ok: 11 22 33 44 55 66 77 88
   le_u64 ok: 88 77 66 55 44 33 22 11
   big bitstruct ok: 7f 45 4c 46
   little bitstruct ok: 7f 45 4c 46
   scalar endian types ok
   native u16: big (12 34)
   endian test passed

Only the plain ``u16`` line changes. Explicit ``be_*``/``le_*`` results are identical in both builds.

The check in the test suite is:

.. code-block:: console

   $ ./build/endian_test | grep "native u16"
   native u16: little (34 12)
   $ ./build/endian_test_be | grep "native u16"
   native u16: big (12 34)

.. _6-the-vm-path:

6. The VM path
--------------

The bytecode backend encodes byte order in the sign of the element size for ``OP_INDEX_LOAD`` / ``OP_INDEX_STORE``:

- positive size: host (little) order,
- negative size: big-endian.

``examples/endian_vm_test.ess``:

.. code-block:: text

   fn main() -> u64 {
       arena 4096 {
           let buf: ptr<u8> = alloc(8);

           let big: ptr<be_u32> = buf;
           big[0] = 0x11223344;
           sys_write(1, buf, 4);

           let little: ptr<le_u32> = buf + 4;
           little[0] = 0x11223344;
           sys_write(1, buf + 4, 4);
       }
       ret 0;
   }

Both execution paths must produce the same bytes:

.. code-block:: console

   $ ./essc --vm examples/endian_vm_test.ess | od -An -tx1 | tr -d ' \n'
   1122334444332211

   $ ./essc --emit-bytecode -o build/endian_vm.essb examples/endian_vm_test.ess
   $ ./essvm build/endian_vm.essb | od -An -tx1 | tr -d ' \n'
   1122334444332211

This is exactly what ``make test-endian`` checks.

.. _vm-limitation-scalar-swaps:

VM limitation: scalar swaps
~~~~~~~~~~~~~~~~~~~~~~~~~~~

The VM implements byte order for typed **pointer** loads and stores. It does **not** swap scalar ``be_*``/``le_*`` values at slot boundaries the way the native backend does. A scalar ``be_u32`` is just a 64-bit value in the VM. If exact scalar storage order matters, use typed pointers or the native backend.

.. _7-decision-table:

7. Decision table
-----------------

+-----------------------------------------------------+-------------------------------------------------------+
| You write                                           | Byte order used                                       |
+=====================================================+=======================================================+
| ``ptr<u16>`` / ``ptr<u32>`` / ``ptr<u64>``          | program default (``--endian``, little unless changed) |
+-----------------------------------------------------+-------------------------------------------------------+
| ``ptr<be_u16>`` / ``ptr<be_u32>`` / ``ptr<be_u64>`` | big                                                   |
+-----------------------------------------------------+-------------------------------------------------------+
| ``ptr<le_u16>`` / ``ptr<le_u32>`` / ``ptr<le_u64>`` | little                                                |
+-----------------------------------------------------+-------------------------------------------------------+
| ``let x: be_u16`` scalar                            | big in its slot; logical value preserved              |
+-----------------------------------------------------+-------------------------------------------------------+
| ``let x: le_u16`` scalar                            | little in its slot; logical value preserved           |
+-----------------------------------------------------+-------------------------------------------------------+
| ``let x: u16`` scalar                               | program default in its slot                           |
+-----------------------------------------------------+-------------------------------------------------------+
| ``bitpack(@endian(big) ...)`` stored directly       | big                                                   |
+-----------------------------------------------------+-------------------------------------------------------+
| ``bitpack(@endian(little) ...)`` stored directly    | little                                                |
+-----------------------------------------------------+-------------------------------------------------------+
| ``bitpack(no attribute ...)`` stored directly       | program default                                       |
+-----------------------------------------------------+-------------------------------------------------------+
| ``bitpack(...)`` stored via an intermediate ``let`` | pointer's order / program default                     |
+-----------------------------------------------------+-------------------------------------------------------+
| ``u8``, ``u1``…``u8``, ``bin<=8``                   | no swap                                               |
+-----------------------------------------------------+-------------------------------------------------------+
| ``u9``…``u16``                                      | swapped as 2 bytes when needed                        |
+-----------------------------------------------------+-------------------------------------------------------+
| ``u17``…``u32``                                     | swapped as 4 bytes when needed                        |
+-----------------------------------------------------+-------------------------------------------------------+
| ``u33``…``u64``                                     | swapped as 8 bytes when needed                        |
+-----------------------------------------------------+-------------------------------------------------------+

.. _8-building-a-network-header:

8. Building a network header
----------------------------

``examples/net_echo.ess`` builds a ``sockaddr_in`` entirely with typed pointers:

.. code-block:: text

   let sa: ptr<u8> = alloc(16);

   // AF_INET is a host-order u16; the port is network byte order.
   let family: ptr<le_u16> = sa;
   family[0] = 2;                 // AF_INET

   let net_port: ptr<be_u16> = sa + 2;
   net_port[0] = port;            // network byte order

   sa[4] = 127;                   // 127.0.0.1
   sa[5] = 0;
   sa[6] = 0;
   sa[7] = 1;

There are no manual shifts or masks. The pointer types choose the instructions.

.. _9-pitfalls:

9. Pitfalls
-----------

- **Native indexing is byte-addressed.** ``ptr<be_u32> p; p[1]`` is ``base + 1``, not ``base + 4``. Advance with ``p + 4`` or use byte offsets.
- **VM indexing is element-scaled.** The VM computes ``base + index * element_size``, so ``ptr<be_u32> p; p[1]`` is ``base + 4``. Programs that use non-zero typed indices produce different addresses on the two backends.
- **Intermediates lose bitstruct annotations.** Store ``bitpack(...)`` directly to keep ``@endian``.
- **Width rounding.** A 12-bit type is swapped as 16 bits; unused high bits are not preserved.
- **Host default is little.** ``endian_needs_swap`` only returns true for big-endian on the current x86-64 backend. A future big-endian host backend would need the inverse rule.
- **The VM is not byte-identical for scalars or typed indexing.** Pointer byte order matches for index 0; scalar slot representation and index scaling do not.

.. _10-next:

10. Next
--------

The platform ABI and syscall layer are documented in `08-SYSCALLS-AND-ABI.md <08-SYSCALLS-AND-ABI.rst>`_.

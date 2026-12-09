.. _04-memory-and-arenas:

======================
04 — Memory and Arenas
======================

E// has no general-purpose allocator. Non-stack memory comes from arenas: fixed-size regions with bump allocation and deterministic teardown.

.. _1-the-model:

1. The model
------------

.. code-block:: text

   arena 4096 {
       let buf: ptr<u8> = alloc(1024);
       buf[0] = 0xFF;
   } // ess_arena_destroy(base, 4096) is emitted here

An ``arena N { ... }`` block does four things:

1. Allocates ``N`` bytes of anonymous, read/write memory with ``mmap``.
2. Reserves two stack slots: the region base pointer and the current used offset.
3. Makes every ``alloc(size)`` inside the block bump the used offset and return ``base + old_used``.
4. Emits ``munmap(base, N)`` immediately before the block's closing brace.

There is no object header, no free list, no per-allocation metadata, and no destructor. The arena is the allocation.

.. _2-syntax:

2. Syntax
---------

.. code-block:: ebnf

   arena_statement = "arena" INTEGER "{" { statement } "}" ;
   allocation      = "alloc" "(" primary ")" ;

- The arena capacity is an integer **literal**, not an expression.
- The ``alloc`` size argument is parsed as a **primary** expression. Wrap arithmetic in parentheses: ``alloc((8 + 8))``, not ``alloc(8 + 8)``. The ``alloc(...)`` call itself is a primary expression and may appear in ``let``, assignments, arguments, and arithmetic.
- ``alloc`` is only legal inside an arena block. Using it elsewhere is a compile-time error:

  .. code-block:: console

     $ ./essc /tmp/outside.ess -o /tmp/outside
     essc: /tmp/outside.ess: line 2: alloc outside arena

- The returned pointer is byte-aligned. ``alloc(3)`` followed by ``alloc(8)`` returns addresses three bytes apart; there is no alignment padding.
- ``alloc(0)`` is legal and returns the current bump address without advancing it.
- Arenas nest. ``alloc`` always uses the innermost active arena.

.. _3-a-worked-example:

3. A worked example
-------------------

``examples/arena_test.ess``:

.. code-block:: text

   fn main() -> u64 {
       let banner: ptr<u8> = "arena ok\n";

       arena 4096 {
           let buf: ptr<u8> = alloc(16);

           buf[0] = 97;   // 'a'
           buf[1] = 114;  // 'r'
           buf[2] = 101;  // 'e'
           buf[3] = 110;  // 'n'
           buf[4] = 97;   // 'a'
           buf[5] = 10;   // '\n'
           sys_write(1, buf, 6);

           {
               // Inner scope: alloc still comes from the enclosing arena.
               let buf: ptr<u8> = alloc(8); // shadows the outer buf
               buf[0] = 79;  // 'O'
               buf[1] = 75;  // 'K'
               buf[2] = 10;  // '\n'
               sys_write(1, buf, 3);
           }

           // The outer buf is visible again.
           sys_write(1, buf, 6);
       }

       arena 64 {
           let msg: ptr<u8> = alloc(8);
           msg[0] = 72;  // 'H'
           msg[1] = 105; // 'i'
           msg[2] = 10;  // '\n'
           sys_write(1, msg, 3);
       }

       sys_write(1, banner, 9);
       ret 0;
   }

Output:

.. code-block:: text

   arena
   OK
   arena
   Hi
   arena ok

Both arenas are destroyed at their closing braces, before ``banner`` is printed. The nested block does not create a new arena; its ``alloc`` comes from the enclosing 4096-byte region. The inner ``buf`` shadows the outer one and the outer pointer becomes visible again when the inner scope ends.

.. _4-generated-code:

4. Generated code
-----------------

For the first arena in ``arena_test.ess``, ``essc --emit-asm`` produces:

.. code-block:: nasm

   sub rsp, 32
   mov rdi, 4096
   call ess_arena_create
   mov [rbp-16], rax          ; base
   mov qword [rbp-24], 0      ; used = 0

   mov rdx, 16                ; requested size
   mov rax, [rbp-24]          ; used
   mov rcx, rax               ; old used
   add rax, rdx               ; used + size
   cmp rax, 4096
   ja ess_arena_overflow
   mov [rbp-24], rax          ; commit new used
   mov rax, [rbp-16]          ; base
   add rax, rcx               ; base + old used
   mov [rbp-32], rax          ; buf

At the end of the block, the cleanup sequence is:

.. code-block:: nasm

   mov rdi, [rbp-16]
   mov rsi, 4096
   call ess_arena_destroy
   mov qword [rbp-16], 0
   mov qword [rbp-24], 0
   add rsp, 32

The helpers live in ``src/platform_linux.c``:

.. code-block:: nasm

   ess_arena_create:
       mov rsi, rdi          ; length
       xor edi, edi          ; addr = NULL
       mov edx, 3            ; PROT_READ | PROT_WRITE
       mov r10d, 0x22        ; MAP_PRIVATE | MAP_ANONYMOUS
       mov r8, -1            ; fd = -1
       xor r9d, r9d          ; offset = 0
       mov eax, 9            ; mmap
       syscall
       cmp rax, -1
       jne .ok
       mov rdi, 1
       call ess_exit         ; allocation failure -> exit(1)
   .ok:
       ret

   ess_arena_destroy:
       mov rax, 11           ; munmap
       syscall
       ret

``ess_arena_overflow`` also calls ``ess_exit`` with status 1. A program that exhausts an arena therefore exits rather than corrupting adjacent memory **at the allocator level**. Individual pointer writes are not bounds-checked; see `§7 <7-limits-and-safety_>`_.

.. _5-nested-arenas:

5. Nested arenas
----------------

.. code-block:: text

   fn main() -> u64 {
       arena 4096 {
           let outer: ptr<u8> = alloc(64);

           arena 1024 {
               let inner: ptr<u8> = alloc(16);
               inner[0] = 1;
               // inner is released here
           }

           outer[0] = 2; // still valid
       }
       ret 0;
   }

The inner arena is a separate ``mmap``. Nested scopes without an ``arena`` keyword (plain ``{ ... }``) do **not** allocate a new region; they only create a new lexical scope and reuse the innermost arena.

.. _6-arenas-in-loops:

6. Arenas in loops
------------------

A new arena is created and destroyed on every iteration. ``examples/net_echo.ess`` uses this to give each connection its own region:

.. code-block:: text

   let served: u64 = 0;
   while (served < limit) {
       let conn: u64 = sys_accept(srv, 0, 0);
       if (conn < 0) {
           sys_write(2, "net_echo: accept failed\n", 24);
           ret 4;
       }

       arena 4096 {
           let req: ptr<u8> = alloc(1024);
           let got: u64 = sys_read(conn, req, 1024);
           if (got > 0) {
               sys_write(1, "request: ", 9);
               sys_write(1, req, got);
               sys_write(conn, "E// echo\n", 9);
           }
           sys_close(conn);
       }
       served = served + 1;
   }

The request buffer dies deterministically at the closing brace, before the next connection is accepted. This is the pattern the advanced test verifies with two sequential TCP connections.

.. _7-limits-and-safety:

7. Limits and safety
--------------------

- **No alignment.** Allocations are byte-packed. If a pointer target requires alignment for a wider store (``ptr<u64>``), place it at a naturally aligned offset yourself, or allocate the wider types first.
- **No realloc, no free.** You cannot return memory to an arena early. Use a smaller arena or a nested scope.
- **No bounds-checked indexing.** The bump check protects the arena's ``used`` counter. It does not protect ``buf[i]``. Writing past ``alloc(n)`` can corrupt other allocations, another arena, or unmapped memory. The OS will fault on unmapped pages; it will not validate your intent.
- **Pointer escape is rejected.** The analyzer records which arena a pointer came from. Using the name after the arena closes is an error:

  .. code-block:: text

     arena 64 {
         let p: ptr<u8> = alloc(8);
     }
     sys_write(1, p, 1); // error: arena pointer 'p' out of scope

  .. code-block:: console

     essc: examples/fail_scope.ess: line 6: arena pointer 'p' out of scope

- **Arena capacity is a literal.** ``arena n { ... }`` where ``n`` is a variable is not supported.
- **The arena's memory is anonymous.** It is zero-filled by the kernel on first touch, but E// does not re-zero reused stack slots or arena memory.
- **The VM differs.** ``--vm``/``essvm`` allocate arenas with ``malloc`` and release them with ``free``; the generated native code uses ``mmap``/``munmap``. Both enforce the same bump-overflow rule.

.. _8-stack-memory:

8. Stack memory
---------------

Ordinary ``let`` variables live in stack slots. The analyzer assigns slot indices; the backend maps slot ``s`` to ``[rbp - 8*(s+1)]``. For a scope with ``L`` slots, the backend reserves ``((L + 1) / 2) * 16`` bytes, rounded to a 16-byte boundary, and releases it at scope exit.

A function's frame starts with:

.. code-block:: nasm

   push rbp
   mov rbp, rsp
   sub rsp, <function stack bytes>

and each nested scope adjusts ``rsp`` again:

.. code-block:: nasm

   sub rsp, 16
   ; ... locals ...
   add rsp, 16

Arena scopes add 16 bytes for the base and used slots, plus their body's stack usage.

.. _9-register-bound-variables:

9. Register-bound variables
---------------------------

``reg`` variables do not consume a stack slot:

.. code-block:: text

   reg rbx counter: u64 = 41;
   counter = counter + 1;

.. code-block:: nasm

   mov rbx, 41
   mov rax, rbx
   push rax
   mov rax, 1
   mov r11, rax
   pop rax
   add rax, r11
   mov rbx, rax

They still follow lexical scoping in the analyzer, but their storage is a physical register. The backend does not spill or restore them across helper calls, so use callee-saved registers for values that must survive a syscall. See `06-HARDWARE-AND-BINARY.md <06-HARDWARE-AND-BINARY.rst>`_.

.. _10-choosing-an-arena-size:

10. Choosing an arena size
--------------------------

Arena capacity is a hard upper bound. The tests use small values to make the bound obvious:

+------------------------+---------------------+---------------------------+
| Program                | Arena               | Allocation                |
+========================+=====================+===========================+
| ``arena_test.ess``     | 4096, then 64       | 16, 8, then 8             |
+------------------------+---------------------+---------------------------+
| ``ownership_test.ess`` | 64                  | 8                         |
+------------------------+---------------------+---------------------------+
| ``hw_test.ess``        | 32                  | 2                         |
+------------------------+---------------------+---------------------------+
| ``vm_test.ess``        | 64                  | 8                         |
+------------------------+---------------------+---------------------------+
| ``elf_reader.ess``     | 4096                | 64 header + 16 hex buffer |
+------------------------+---------------------+---------------------------+
| ``net_echo.ess``       | 4096 per connection | 1024 request              |
+------------------------+---------------------+---------------------------+
| ``endian_test.ess``    | 4096                | 64 scratch                |
+------------------------+---------------------+---------------------------+

If you need more than one region with different lifetimes, nest arenas or open a new arena in the appropriate scope. Do not size an arena to “whatever the program needs” unless that bound is genuinely known.

.. _11-next:

11. Next
--------

Ownership and ``move`` are the other half of E//'s memory discipline: `05-OWNERSHIP-SYSTEM.md <05-OWNERSHIP-SYSTEM.rst>`_.

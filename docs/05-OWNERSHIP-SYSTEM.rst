.. _05-ownership-system:

=====================
05 — Ownership System
=====================

E// has a deliberately small ownership model: values are single-owner by convention, ``move`` transfers ownership explicitly, and the analyzer rejects use after a move. It is not a borrow checker.

.. _1-the-rules:

1. The rules
------------

1. ``move name`` transfers the value and marks ``name`` as moved.
2. Any later use of ``name`` in the same function is a compile-time error.
3. A second ``move name`` is also an error.
4. The check is static and traversal-ordered: once the analyzer sees the move, the name is moved for all following code, even if the move sits inside a conditional or loop.
5. Plain assignment or ``let`` copying is **not** a move. ``let y: ptr<u8> = x;`` copies the address; ``x`` remains usable.
6. ``send_buffer(value)`` is the ownership sink. It consumes a value semantically, but only ``move`` changes the analyzer's state. ``send_buffer(buf)`` copies; ``send_buffer(move buf)`` transfers.
7. Moving an arena pointer does not end the arena. The arena is still destroyed at its closing brace; the move only prevents further use of that name.

.. _2-the-canonical-example:

2. The canonical example
------------------------

``examples/ownership_test.ess``:

.. code-block:: text

   fn main() -> u64 {
       arena 64 {
           let buf: ptr<u8> = alloc(8);

           buf[0] = 79; // 'O'
           buf[1] = 75; // 'K'
           buf[2] = 10; // '\n'
           sys_write(1, buf, 3);

           // Ownership moves to the sink; buf is now moved-out.
           send_buffer(move buf);
       }

       sys_write(1, "ok\n", 3);
       ret 0;
   }

Output:

.. code-block:: text

   OK
   ok

The native code for the sink is a comment, not an instruction:

.. code-block:: nasm

   mov rdi, 1
   mov rsi, [rbp-24]
   mov rdx, 3
   call ess_sys_write
   ; send_buffer consumed ownership
   mov rdi, [rbp-8]
   mov rsi, 64
   call ess_arena_destroy

``send_buffer`` is a language-level ownership marker. It has no runtime representation and does not free anything. The arena cleanup is what releases the memory.

.. _3-use-after-move:

3. Use after move
-----------------

``examples/fail_move.ess``:

.. code-block:: text

   fn main() -> u64 {
       arena 64 {
           let buf: ptr<u8> = alloc(8);
           send_buffer(move buf);
           buf[0] = 1; // error: use of moved 'buf'
       }
       ret 0;
   }

.. code-block:: console

   $ ./essc examples/fail_move.ess -o build/fail_move
   essc: examples/fail_move.ess: line 6: use of moved 'buf'
   $ echo $?
   1

The test suite also checks a second move:

.. code-block:: text

   send_buffer(move buf);
   send_buffer(move buf); // error: use of moved 'buf'

and verifies that the diagnostic is exactly one line.

.. _4-what-use-includes:

4. What “use” includes
----------------------

The analyzer resolves every identifier through the same symbol lookup, so all of these are rejected after a move:

.. code-block:: text

   send_buffer(move buf);

   buf[0] = 1;            // indexed store base
   let x: u64 = buf[0];   // index load base
   sys_write(1, buf, 4);  // call argument
   let p: ptr<u8> = buf;  // initializer
   buf = other;           // assignment target
   send_buffer(buf);      // second use

The error is generated at the point of use:

.. code-block:: text

   line N: use of moved 'buf'

.. _5-flow-insensitive-checking:

5. Flow-insensitive checking
----------------------------

The check follows source order, not runtime control flow:

.. code-block:: text

   let buf: ptr<u8> = alloc(8);

   if (argc() > 1) {
       send_buffer(move buf);
   }

   buf[0] = 1; // error: use of moved 'buf'

Even though the move only happens on one branch, the analyzer has already marked the symbol moved by the time it reaches the store. This is conservative and predictable. If a value is conditionally transferred, structure the code so the moved path does not rejoin a use of the same name.

The same applies to loops:

.. code-block:: text

   while (running) {
       send_buffer(move buf); // analyzer marks buf moved here
   }
   buf[0] = 1; // error, even if the loop never ran

The system is intentionally not a data-flow analysis. It is a local, linear rule that is easy to explain.

.. _6-copying-versus-moving:

6. Copying versus moving
------------------------

.. code-block:: text

   arena 64 {
       let a: ptr<u8> = alloc(8);
       let b: ptr<u8> = a;   // copy of the address; a is still valid
       b[0] = 1;
       a[0] = 2;             // allowed; both names alias the same byte
   }

E// has no reference counting and no borrow tracking. Copying a pointer creates an alias. The analyzer will not warn about it, and mutating through either name affects the same memory. The language trusts the programmer here; determinism comes from the arena lifetime, not from alias analysis.

Moving a non-pointer value is accepted but has no special runtime effect:

.. code-block:: text

   let n: u64 = 42;
   send_buffer(move n);
   // n is now compile-time dead

There is no ownership transfer for stack integers at runtime; the move exists to document intent and to make later use an error.

.. _7-arena-lifetime-checks:

7. Arena lifetime checks
------------------------

Ownership and arena lifetime are separate checks:

- **Move** answers: “has this name been transferred?”
- **Arena expiry** answers: “does this name point into a region that no longer exists?”

The analyzer records the arena identity of pointers created by ``alloc``. On scope exit, arena-owned names are added to an expired list. A later lookup that misses active symbols checks that list:

.. code-block:: console

   $ ./essc examples/fail_scope.ess -o build/fail_scope
   essc: examples/fail_scope.ess: line 6: arena pointer 'p' out of scope

The generated code also zeroes the base and used slots after ``ess_arena_destroy``:

.. code-block:: nasm

   call ess_arena_destroy
   mov qword [rbp-8], 0
   mov qword [rbp-16], 0

That is defensive code generation, but the compile-time expiry check is what prevents the dangling use.

.. _8-ownership-and-system-calls:

8. Ownership and system calls
-----------------------------

A syscall does not take ownership. Passing an arena pointer to ``sys_write`` or ``sys_read`` does not move it:

.. code-block:: text

   arena 4096 {
       let buf: ptr<u8> = alloc(1024);
       let n: u64 = sys_read(fd, buf, 1024);
       sys_write(1, buf, n);   // still valid
   }

The buffer remains owned by the current scope and is released when the arena closes. Similarly, ``sys_run`` borrows the command string; it does not consume it.

.. _9-what-the-system-does-not-do:

9. What the system does not do
------------------------------

- No borrow checker, lifetimes, or alias analysis.
- No automatic move insertion. You write ``move``.
- No move out of an arena into an outer owner. Arena pointers do not escape; copy the bytes if you need them outside.
- No destructor calls on move. ``send_buffer`` emits no code.
- No partial moves of structs (there are no general structs).
- No move tracking across functions (there are no user-function calls).

These limits are consistent with the size of the compiler. The rule set is intentionally small enough to keep in mind while writing systems code.

.. _10-diagnostics-summary:

10. Diagnostics summary
-----------------------

+---------------------------+--------------------------------------------+
| Situation                 | Diagnostic                                 |
+===========================+============================================+
| Use after ``move``        | ``line N: use of moved 'x'``               |
+---------------------------+--------------------------------------------+
| Move twice                | ``line N: use of moved 'x'``               |
+---------------------------+--------------------------------------------+
| Arena pointer after scope | ``line N: arena pointer 'x' out of scope`` |
+---------------------------+--------------------------------------------+
| ``alloc`` outside arena   | ``line N: alloc outside arena``            |
+---------------------------+--------------------------------------------+
| Unknown name              | ``line N: undeclared 'x'``                 |
+---------------------------+--------------------------------------------+

Examples:

.. code-block:: console

   $ ./essc examples/fail_move.ess -o build/fail_move
   essc: examples/fail_move.ess: line 6: use of moved 'buf'

   $ ./essc tests/double_move.ess -o build/double_move
   essc: tests/double_move.ess: line 5: use of moved 'buf'

   $ ./essc tests/expired_arena.ess -o build/expired
   essc: tests/expired_arena.ess: line 6: arena pointer 'p' out of scope

.. _11-next:

11. Next
--------

Hardware control — raw bytes, register binding, inline assembly, and bitstructs — is covered in `06-HARDWARE-AND-BINARY.md <06-HARDWARE-AND-BINARY.rst>`_.

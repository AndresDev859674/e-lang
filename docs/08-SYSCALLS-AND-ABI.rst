.. _08-syscalls-and-abi:

=====================
08 — Syscalls and ABI
=====================

E// links directly against the Linux x86-64 syscall interface. There is no libc, no dynamic loader, no ``crt0``, and no ``errno``. This chapter documents the process entry sequence, the helper ABI, every builtin, and the exact calling conventions the generated code relies on.

.. _1-process-entry:

1. Process entry
----------------

Every executable is a static ELF64 with its entry point at ``_start``. The platform layer emits:

.. code-block:: nasm

   section .data
   ess_argc: dq 0
   ess_argv: dq 0

   section .text
   global _start
   _start:
       mov rdi, [rsp]          ; argc is the first word on the initial stack
       mov [rel ess_argc], rdi
       lea rdi, [rsp+8]        ; argv follows argc
       mov [rel ess_argv], rdi
       call main
       mov rdi, rax
       call ess_exit

``ess_exit`` is a three-instruction helper around ``exit_group``:

.. code-block:: nasm

   ess_exit:
       mov rax, 60             ; exit_group
       syscall

``main``'s return value becomes the process exit status. The kernel observes only the low eight bits, so ``ret 256`` exits with status ``0``. ``main`` must return; falling off the end of a function emits ``ret 0``.

Because the entry point is raw ``_start``, the initial stack layout is the kernel's, not a C runtime's:

.. code-block:: text

   rsp + 0      argc
   rsp + 8      argv[0]
   rsp + 16     argv[1]
   ...
   rsp + ...    NULL
   rsp + ...    envp[...]

``argc()`` and ``argv(n)`` read the two saved globals. They do not copy or validate anything.

.. _2-calling-convention:

2. Calling convention
---------------------

Generated code uses the standard System V AMD64 argument order for both helpers and syscalls:

+----------+----------+
| Argument | Register |
+==========+==========+
| 1        | ``rdi``  |
+----------+----------+
| 2        | ``rsi``  |
+----------+----------+
| 3        | ``rdx``  |
+----------+----------+
| 4        | ``r10``  |
+----------+----------+
| 5        | ``r8``   |
+----------+----------+
| 6        | ``r9``   |
+----------+----------+

The kernel's ``syscall`` instruction takes the syscall number in ``rax``, returns in ``rax``, and clobbers ``rcx`` and ``r11``. Helpers are ordinary ``call`` targets and return with ``ret``, leaving the result in ``rax``.

Only ``ess_sys_run`` saves callee-saved registers (``rbx``, ``r12``–``r15``), because it performs ``fork``, ``execve``, and ``wait4``. The other helpers are thin ``syscall`` wrappers and do not touch callee-saved registers.

.. _signed-results:

Signed results
~~~~~~~~~~~~~~

Syscalls return a raw 64-bit value. On failure Linux returns ``-errno`` in two's complement, which appears as a very large unsigned number if you print it as ``u64``. E// comparisons are **signed** at the machine level (``setl``, ``jge``, ``jl``, …), so the idiomatic check works:

.. code-block:: text

   let fd: u64 = sys_open(path, 0);
   if (fd < 0) {
       sys_write(2, "open failed\n", 12);
       ret 1;
   }

Generated:

.. code-block:: nasm

   call ess_sys_open
   mov [rbp-24], rax
   mov rax, [rbp-24]
   push rax
   mov rax, 0
   mov r11, rax
   pop rax
   cmp rax, r11
   jge .if_end_3

``-ENOENT`` (``0xFFFFFFFFFFFFFFFE``) compares less than zero under ``jge``. This relies on signed comparison; unsigned comparison would make every error look positive.

.. _3-helper-reference:

3. Helper reference
-------------------

All helpers are emitted into every executable, whether or not the program calls them. They live in ``src/platform_linux.c``.

+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| Helper                 | Syscall                       | Number   | Arguments                                                                 | Result                                 |
+========================+===============================+==========+===========================================================================+========================================+
| ``ess_exit``           | ``exit_group``                | 60       | ``rdi`` = status                                                          | does not return                        |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_write``      | ``write``                     | 1        | ``rdi`` fd, ``rsi`` buffer, ``rdx`` count                                 | bytes written or ``-errno``            |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_open``       | ``open``                      | 2        | ``rdi`` path, ``rsi`` flags; mode fixed to ``0644``                       | fd or ``-errno``                       |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_close``      | ``close``                     | 3        | ``rdi`` fd                                                                | ``0`` or ``-errno``                    |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_read``       | ``read``                      | 0        | ``rdi`` fd, ``rsi`` buffer, ``rdx`` count                                 | bytes read or ``-errno``               |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_arena_create``   | ``mmap``                      | 9        | ``rdi`` size                                                              | base address or exit(1)                |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_arena_destroy``  | ``munmap``                    | 11       | ``rdi`` base, ``rsi`` size                                                | ``0`` or ``-errno``                    |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_socket``     | ``socket``                    | 41       | ``rdi`` domain, ``rsi`` type, ``rdx`` protocol                            | fd or ``-errno``                       |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_accept``     | ``accept``                    | 43       | ``rdi`` fd, ``rsi`` addr, ``rdx`` addrlen                                 | fd or ``-errno``                       |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_bind``       | ``bind``                      | 49       | ``rdi`` fd, ``rsi`` addr, ``rdx`` len                                     | ``0`` or ``-errno``                    |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_listen``     | ``listen``                    | 50       | ``rdi`` fd, ``rsi`` backlog                                               | ``0`` or ``-errno``                    |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_setsockopt`` | ``setsockopt``                | 54       | ``rdi`` fd, ``rsi`` level, ``rdx`` optname, ``r10`` optval, ``r8`` optlen | ``0`` or ``-errno``                    |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+
| ``ess_sys_run``        | ``fork``/``execve``/``wait4`` | 57/59/61 | ``rdi`` command string                                                    | child exit status, or ``1`` on failure |
+------------------------+-------------------------------+----------+---------------------------------------------------------------------------+----------------------------------------+

Notes:

- ``ess_sys_open`` hard-codes ``mode = 420`` (``0644``) in ``edx``. The mode is ignored unless the flags include ``O_CREAT``. ``flags`` is passed through unchanged, so ``O_RDONLY = 0``, ``O_WRONLY = 1``, ``O_RDWR = 2``, ``O_CREAT = 64``, ``O_TRUNC = 512``, ``O_APPEND = 1024``. A common create/truncate open is ``577`` (``1 | 64 | 512``).
- ``ess_sys_run`` runs ``/bin/sh -c <command>`` after ``fork``. The child inherits stdin/stdout/stderr, so command output appears on the program's own descriptors. The parent waits and extracts the exit status. If ``fork`` fails, ``wait4`` fails, or the child is killed by a signal, it returns ``1``. If ``execve`` fails the child exits ``127``.
- ``ess_arena_create`` calls ``ess_exit(1)`` on ``mmap`` failure. ``ess_arena_overflow`` does the same when the bump pointer exceeds capacity.
- ``ess_arena_destroy`` expects ``rdi`` and ``rsi`` already set to base and size; the generated arena epilogue loads them.

Verified file round-trip:

.. code-block:: text

   fn main() -> u64 {
       let path: ptr<u8> = "/tmp/ess_io_test.txt";
       let fd: u64 = sys_open(path, 577);   // O_WRONLY | O_CREAT | O_TRUNC
       if (fd < 0) { sys_write(2, "open failed\n", 12); ret 1; }
       sys_write(fd, "abc\n", 4);
       sys_close(fd);

       arena 64 {
           let buf: ptr<u8> = alloc(8);
           let rfd: u64 = sys_open(path, 0);
           let n: u64 = sys_read(rfd, buf, 8);
           sys_close(rfd);
           sys_write(1, buf, n);
       }
       ret 0;
   }

.. code-block:: console

   $ ./essc /tmp/file.ess -o /tmp/file && /tmp/file
   abc
   $ od -An -tx1 /tmp/ess_io_test.txt
    61 62 63 0a

Verified ``sys_run``:

.. code-block:: text

   fn main() -> u64 {
       let st: u64 = sys_run("exit 7");
       sys_write(1, "ran\n", 4);
       ret st;
   }

.. code-block:: console

   $ ./essc /tmp/run.ess -o /tmp/run && /tmp/run; echo "exit=$?"
   ran
   exit=7

.. _4-builtins:

4. Builtins
-----------

Builtins are compiler-known names, not user functions. The analyzer enforces their arity; the backend emits the call inline.

+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| Builtin                                                | Args | Form                    | Result                                          |
+========================================================+======+=========================+=================================================+
| ``argc()``                                             | 0    | expression              | process argument count                          |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``argv(n)``                                            | 1    | expression              | ``ptr<u8>`` to argument ``n`` (no bounds check) |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``rdtsc()``                                            | 0    | expression              | 64-bit timestamp counter                        |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_write(fd, buf, len)``                            | 3    | **statement only**      | bytes written (discarded)                       |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_open(path, flags)``                              | 2    | statement or expression | fd or negative error                            |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_read(fd, buf, len)``                             | 3    | statement or expression | bytes read or negative error                    |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_close(fd)``                                      | 1    | statement or expression | 0 or negative error                             |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_run(cmd)``                                       | 1    | statement or expression | child exit status                               |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_socket(domain, type, protocol)``                 | 3    | **expression only**     | fd or negative error                            |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_bind(fd, addr, len)``                            | 3    | **expression only**     | 0 or negative error                             |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_listen(fd, backlog)``                            | 2    | **expression only**     | 0 or negative error                             |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_accept(fd, addr, addrlen)``                      | 3    | **expression only**     | conn fd or negative error                       |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``sys_setsockopt(fd, level, optname, optval, optlen)`` | 5    | **expression only**     | 0 or negative error                             |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+
| ``send_buffer(value)``                                 | 1    | **statement only**      | no code; ownership sink                         |
+--------------------------------------------------------+------+-------------------------+-------------------------------------------------+

The split is a parser limitation, not a design statement: ``sys_write`` and ``send_buffer`` parse as call statements, while the others parse as call expressions. A socket builtin cannot stand alone as a statement; assign it to a variable:

.. code-block:: text

   let srv: u64 = sys_socket(2, 1, 0);

Conversely, ``sys_open``/``sys_read``/``sys_close``/``sys_run`` work in either position. ``sys_write`` cannot be used in an expression:

.. code-block:: text

   let n: u64 = sys_write(1, "x", 1);   // parse error

``argv(n)`` computes ``*(ess_argv + n * 8)``; the argument must be a valid index. ``argv(0)`` is the executable path as invoked. Strings and argument vectors are NUL-terminated by the kernel.

Verified argument walk:

.. code-block:: text

   fn main() -> u64 {
       let n: u64 = argc();
       let i: u64 = 0;
       while (i < n) {
           let p: ptr<u8> = argv(i);
           let j: u64 = 0;
           while (p[j] != 0) { sys_write(1, p + j, 1); j = j + 1; }
           sys_write(1, "\n", 1);
           i = i + 1;
       }
       ret 0;
   }

.. code-block:: console

   $ ./essc /tmp/args2.ess -o /tmp/args2 && /tmp/args2 alpha beta
   /tmp/args2
   alpha
   beta

``rdtsc()`` returns ``(rdx << 32) | rax``, the invariant TSC on x86-64. It is not serializing; for timing loops, pair it with the work being measured and be aware that the CPU may reorder around it. ``examples/fib_bench.ess`` uses it for a coarse cycle count.

.. _5-strings-and-buffers:

5. Strings and buffers
----------------------

String literals are emitted once in ``.rodata`` with a trailing NUL:

.. code-block:: nasm

   section .rodata
   str_0: db 0x48, 0x65, 0x6C, 0x6C, 0x6F, 0x20, 0x57, 0x6F, 0x72, 0x6C, 0x64, 0x21, 0x0A, 0x00

A literal used as ``ptr<u8>`` points at its first byte. The explicit length you pass to ``sys_write`` should not include the NUL. The NUL exists so that ``sys_run`` and ``sys_open`` receive valid C strings when a literal is passed directly:

.. code-block:: text

   sys_run("uname -a");

Buffers read by ``sys_read`` are not NUL-terminated by the kernel. If you need a C string, allocate one extra byte and write ``buf[n] = 0`` yourself.

.. _6-networking-example:

6. Networking example
---------------------

``examples/net_echo.ess`` builds a ``sockaddr_in`` in an arena and uses the socket helpers. The relevant calls:

.. code-block:: text

   let srv: u64 = sys_socket(2, 1, 0);                  // AF_INET, SOCK_STREAM
   if (srv < 0) { sys_write(2, "net_echo: socket failed\n", 24); ret 1; }

   let opt: u64 = sys_setsockopt(srv, 1, 2, one, 4);    // SOL_SOCKET, SO_REUSEADDR
   let rc: u64 = sys_bind(srv, sa, 16);
   if (rc < 0) { sys_write(2, "net_echo: bind failed\n", 22); ret 2; }

   rc = sys_listen(srv, 4);
   if (rc < 0) { sys_write(2, "net_echo: listen failed\n", 24); ret 3; }

   while (served < limit) {
       let conn: u64 = sys_accept(srv, 0, 0);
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
   sys_close(srv);

Generated code for the socket call:

.. code-block:: nasm

   mov rdi, 2
   mov rsi, 1
   mov rdx, 0
   call ess_sys_socket
   mov [rbp-72], rax

and for ``setsockopt``, which needs the fifth syscall argument in ``r8``:

.. code-block:: nasm

   mov rdi, [rbp-72]
   mov rsi, 1
   mov rdx, 2
   mov r10, [rbp-80]
   mov r8, 4
   call ess_sys_setsockopt

The ``sockaddr_in`` is assembled with byte-addressed stores and typed pointers:

.. code-block:: text

   let family: ptr<le_u16> = sa;
   family[0] = 2;                 // AF_INET
   let net_port: ptr<be_u16> = sa + 2;
   net_port[0] = port;            // network byte order
   sa[4] = 127;
   sa[5] = 0;
   sa[6] = 0;
   sa[7] = 1;

No ``htons`` helper is needed; the pointer type selects the byte order. See `07-ENDIANNESS.md <07-ENDIANNESS.rst>`_.

This is verified by ``make test-advanced``, which starts the echo server on port 18080, connects twice from Python, checks both echoes, and confirms the process exits after the requested number of connections.

.. _7-stack-frames-and-alignment:

7. Stack frames and alignment
-----------------------------

A function starts with:

.. code-block:: nasm

   push rbp
   mov rbp, rsp
   sub rsp, 16

and ends with:

.. code-block:: nasm

   mov rsp, rbp
   pop rbp
   ret

Nested scopes adjust ``rsp`` by a multiple of 16 (``sub rsp, 16`` … ``add rsp, 16``). At process entry ``rsp`` is 16-byte aligned; ``call main`` pushes 8, ``push rbp`` restores 16-byte alignment, and every scope adjustment is a multiple of 16. Helper calls therefore satisfy the SysV requirement that ``rsp`` be 16-byte aligned *before* the ``call``. The E// compiler has no SSE spills or varargs, but keeping the invariant makes inline ``asm`` and future FFI predictable.

Slot ``s`` is always ``[rbp - 8*(s+1)]``. This is an implementation detail of the x86-64 backend, not a stable ABI; the bytecode backend has its own slot layout. See `09-COMPILER-INTERNALS.md <09-COMPILER-INTERNALS.rst>`_.

.. _8-what-is-absent:

8. What is absent
-----------------

- **No ``errno``.** Errors are the raw negative return value.
- **No libc.** No ``printf``, ``malloc``, ``memcpy``, or startup files. Only the helpers above.
- **No dynamic linking.** ``ld`` produces a static ELF with ``_start`` as the entry.
- **No user function parameters or calls.** Only ``main`` is called by ``_start``. Additional ``fn`` definitions are emitted as labels but cannot be invoked from E//.
- **No signal handling, threads, or ``clone``.** Those syscalls are not wrapped.
- **No ``syscall`` builtin.** Arbitrary syscalls require inline ``asm``.
- **No environment access.** ``envp`` sits after ``argv``, but there is no ``envp()`` builtin; you would have to walk the stack manually.
- **No ``mmap`` builtin.** Arenas are the only source of dynamic memory.
- **Bytecode backend.** Only ``sys_write`` and ``send_buffer`` are implemented; all other builtins are rejected with ``bytecode: builtin '<name>' not supported`` or ``bytecode: call '<name>' not supported``. See `11-EVM-BYTECODE.md <11-EVM-BYTECODE.rst>`_.

.. _9-adding-a-syscall:

9. Adding a syscall
-------------------

The layering rule is that syscall numbers live only in ``src/platform_linux.c``. To add one:

1. Add a ``void platform_emit_<name>_helper(FILE *out);`` declaration to ``src/platform.h``.
2. Emit the wrapper in ``src/platform_linux.c``. Keep the syscall number there, not in the code generator.
3. Call the emitter from ``codegen_x86_64`` alongside the existing helper emitters.
4. Teach the parser/AST if the builtin needs new syntax. Most builtins reuse the existing call-expression shape.
5. Add the arity to ``builtin_argc()`` in ``src/analyzer.c``, and a backend case in ``src/codegen_x86_64.c``.
6. Decide whether it is expression-only or also a statement. The current parser distinguishes ``STMT_CALL`` and ``EXPR_BUILTIN``.
7. Add a verified example and a ``make test`` target.

If the helper is OS-specific, it belongs in a platform file, not in the shared codegen. See `12-PORTING-GUIDE.md <12-PORTING-GUIDE.rst>`_.

.. _10-next:

10. Next
--------

The compiler pipeline that produces this code is described in `09-COMPILER-INTERNALS.md <09-COMPILER-INTERNALS.rst>`_.

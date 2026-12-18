=================
SDL2 demo in E//
=================

A 640x480 SDL2 window with a bouncing rectangle, written in E// with
``extern fn`` bindings to the system SDL2 shared library. The structs
(``SDL_Rect``, ``SDL_Event``), animation state and event loop are E// code;
SDL2 supplies the window, renderer and timing.

Build and run
-------------

From the repository root:

.. code-block:: console

   $ ./essc build -f demos/sdl_demo/build.ess
   $ ./demos/sdl_demo/build/sdl_demo

``build.ess`` uses ``build_exe("sdl_demo", "main.ess")`` and
``build_link_lib("SDL2")``. The compiler emits ``extern`` declarations for the
SDL2 symbols and links the ELF with the dynamic loader and ``-lSDL2``, so the
resulting binary needs no ``libc`` or C++ runtime of its own.

Alternatively compile directly:

.. code-block:: console

   $ ./essc demos/sdl_demo/main.ess -lSDL2 -o build/sdl_demo

Close the window (the ``SDL_QUIT`` event) to exit.

Footprint
---------

Measured on x86-64 Linux with SDL2 2.32.74 and GCC:

+-----------------------------+----------------------+--------------------------------+
| Program                     | Size (unstripped)    | Runtime dependencies           |
+=============================+======================+================================+
| E// ``sdl_demo``            | about 16 KB          | ``libSDL2-2.0.so.0``, ``libc`` |
+-----------------------------+----------------------+--------------------------------+
| Equivalent C++ SDL2 program | about 16 KB          | ``libSDL2-2.0.so.0``,          |
|                             |                      | ``libstdc++``, ``libc``        |
+-----------------------------+----------------------+--------------------------------+

The executable sizes are close for such a small program, but the E// binary
carries no ``libstdc++`` or ``libgcc_s`` dependency: the E// toolchain emits
machine code directly and does not instantiate the C++ standard library. Exact
sizes vary with the compiler, linker and SDL2 build.

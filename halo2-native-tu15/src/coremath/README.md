# CORE-MATH (six functions)

Unmodified files from https://gitlab.inria.fr/core-math/core-math (MIT, see `LICENSE`), commit
441f0ee772d5643ff21b223ebdaf320505302694: `src/binary64/{sin,cos,tan,atan2,log2,expm1}/*.c`, renamed to `cm_*.c`.

The game's x87 instructions (fsin, fcos, fptan, fpatan, fyl2x, f2xm1) are built on these six. Every system's own
math library rounds the last bit differently (Windows and glibc disagree on about 1.7% of sines); these give the
correctly rounded result, so the same bits everywhere. System Link runs one simulation on every machine and needs
that. The layer in `gen/recomp_types.h` that copies the x87's own error (its 66-bit pi) stays on top.

`coremath.cmake` adds them to a build. They need gcc or clang: the Windows build compiles just these files with
the clang-cl that comes with Visual Studio ("C++ Clang tools for Windows").

# chibicc port for JapOS

chibicc is a small C11 compiler by Rui Ueyama that emits x86-64 assembly
text. JapOS vendors it so that, together with the JapOS assembler (`as`)
and linker (`ld`), `cc hello.c -o hello` works natively on JapOS.

## Origin and license

- Upstream: https://github.com/rui314/chibicc
- Commit: 90d1f7f199cc55b13c7fdb5839d1409806633fdb (2020-12-07, the
  current upstream head)
- Archive: chibicc-90d1f7f199cc55b13c7fdb5839d1409806633fdb.tar.gz
  from the GitHub archive endpoint for that commit
- SHA-256: cadb44e82354002000f6d2bbf41d3155f47a9b3e9abd50a309fdcd9b5ef791e0
- License: MIT, Copyright (c) 2019 Rui Ueyama. The upstream `LICENSE`
  file is preserved unmodified in this directory, and the root `NOTICE`
  file carries the attribution.

## What is vendored

Only what is needed to build and run the compiler:

- `*.c` and `chibicc.h`: the compiler sources, **unmodified**.
- `include/*.h`: chibicc's own freestanding headers (`stdarg.h`,
  `stddef.h`, `stdbool.h`, `float.h`, `stdalign.h`, `stdatomic.h`,
  `stdnoreturn.h`), unmodified. Installed to `/bin/include` in the
  initrd, which is where chibicc looks relative to its own path
  (`dirname(argv[0]) + "/include"`).
- `LICENSE`: unmodified upstream license text.
- `README.md` and `ASSEMBLY.md`: JapOS documentation (MIT).
- `samples/`: hello world and a feature-tour program with the assembly
  chibicc generated for them against the JapOS libc headers.

The upstream test suite, Makefile, and README are not vendored.

## Modifications to upstream

None. The compiler binary `/bin/chibicc` is built from the vendored
sources exactly as downloaded. Two upstream behaviours are worked around
outside the compiler instead of by patching it:

1. The upstream driver hardcodes a Linux toolchain: it assembles with an
   external `as` and links by invoking `ld` with glibc crt files,
   `-dynamic-linker /lib64/ld-linux-x86-64.so.2`, and GCC library paths.
   JapOS therefore never uses chibicc as the driver. `/bin/cc` is a small
   JapOS driver (`userland/utils/cc.c`, MIT) that runs
   `/bin/chibicc -S` to get assembly, then the JapOS `/bin/as`, then the
   JapOS `/bin/ld`. Direct use of `/bin/chibicc` is still possible for
   `-S`, `-E`, and `-M`.
2. The default include search path is `/bin/include`, then
   `/usr/local/include`, `/usr/include/x86_64-linux-gnu`, and
   `/usr/include`. The initrd installs the JapOS libc headers in
   `/usr/include`, so `#include <stdio.h>` resolves with no flags.

## How `cc` builds a program

- `cc -S hello.c` runs `chibicc -S` and writes `hello.s`.
- `cc -c hello.c` compiles to a temporary `.s` and runs
  `/bin/as -o hello.o tmp.s`.
- `cc hello.c -o hello` compiles and assembles each `.c`/`.s` input,
  then links with
  `ld -o hello /usr/lib/crt0.o <objects> <user -l/-L/-Wl args> -L/usr/lib /usr/lib/libc.a`.
  The initrd ships `/usr/lib/crt0.o` and `/usr/lib/libc.a` for this.
- `-E`, `-M`, and `-###` are passed through to chibicc. `-I`, `-D`,
  `-U`, `-include`, `-x`, `-idirafter`, and other compiler flags are
  forwarded. `-static` is accepted and ignored (everything is static);
  `-shared` is rejected.
- The JapOS assembler (`/bin/as`, phase 2) has landed, so `-S` and `-c`
  work. Link mode still fails with a clear `cc: cannot run /bin/ld: ...`
  message until the JapOS `ld` lands in phase 3. See
  `../toolchain/README.md` for the object format contract.

## libc support added for chibicc

The JapOS libc gained, as JapOS MIT code with no comments: `glob.h` with
a working `glob`/`globfree`, `libgen.h` with `dirname`/`basename`,
`strings.h` with `ffs`/`ffsl`/`ffsll`, a self-contained `stdint.h`,
`open_memstream`, `mkstemp`/`mkdtemp`, `execvp`/`execlp`,
`ctime_r`/`asctime`/`asctime_r`, and `strtof`/`strtold`. The libc
headers were also made parseable by chibicc itself (`_Noreturn` instead
of `__attribute__((noreturn))` in `stdlib.h`), so programs compiled on
JapOS can include them; chibicc compiles its own sources against these
headers cleanly.

## Assembly output

See `ASSEMBLY.md` for the complete inventory of directives,
instructions, operand forms, labels, and relocations chibicc emits.
That document is the specification for the JapOS assembler.

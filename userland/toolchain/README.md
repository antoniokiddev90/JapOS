# JapOS toolchain: as (phase 2) and ld (phase 3)

`as.c` is the JapOS x86-64 assembler, written from scratch for JapOS
(MIT, like the rest of JapOS). It assembles the AT&T syntax assembly
text that chibicc emits (see `../chibicc/ASSEMBLY.md` for the exact
input language) plus a reasonable amount of hand-written inline
`asm()` material. Anything it does not support is a clear
`file:line: message` error with a nonzero exit; it never silently
emits wrong code.

`ld.c` is the JapOS static linker, also written from scratch for
JapOS (MIT). It links the objects `as` emits plus clang-built
objects such as `crt0.o` and the members of `libc.a` into one static
`ET_EXEC` executable. This file documents both tools and the
contract between them.

## CLI

```
as -o output.o input.s
as input.s -o output.o
as -o output.o -          (read assembly from stdin)
```

`-oFILE`, `--output=FILE`, `--64`, and `-g` are accepted. With no
`-o`, the output is `a.out`. `--version` and `--help` print and exit.
The JapOS `cc` driver calls `/bin/as -o out.o tmp.s`.

The same source compiles on a Linux host with a plain
`cc -std=c11 -Wall -Wextra -o as userland/toolchain/as.c`, which is
how it is tested against the GNU assembler and linker before the
JapOS `ld` exists.

## Input language

- Directives: `.file`, `.loc`, `.ident` (ignored), `.text`, `.data`,
  `.bss`, `.rodata`, `.section name,"flags",@progbits|@nobits`
  (flags `a`, `w`, `x`, `T`), `.globl`/`.global`, `.local`, `.weak`,
  `.type` (`@function`, `@object`, `@notype`, `@tls_object`,
  `@gnu_indirect_function`), `.size name, N`, `.align`/`.balign N`
  (byte boundary), `.p2align N`, `.byte`, `.word`/`.value`/`.short`,
  `.long`/`.int`, `.quad` (all with comma-separated values, symbolic
  values allowed in `.long` and `.quad`), `.zero`/`.space`/`.skip`,
  `.comm name, size[, align]`, `.ascii`, `.asciz`, `.string`.
- Labels: named labels, `.L.*` labels, and reusable numeric labels
  `1:`/`2:` with `1f`/`2f`/`1b`/`2b` references. Several statements
  per line separated by `;`. `#` comments.
- Operands: all general registers (`%al` to `%r15`, including `%ah`
  and `%spl` forms), `%xmm0`-`%xmm15`, `%st(n)`, segment registers,
  immediates (decimal and hex, signed and unsigned 64-bit,
  `$symbol@tpoff`, `$symbol` absolute), memory operands
  `disp(%base)`, `disp(%base,%index,scale)`, `symbol(%rip)`,
  `symbol@GOTPCREL(%rip)`, `symbol@tlsgd(%rip)`, absolute
  `symbol`/`disp`, segment override `%fs:0`, and indirect branch
  targets `*%reg` / `*mem`.
- Instructions: the full chibicc inventory from
  `../chibicc/ASSEMBLY.md` (mov/lea/push/pop/xchg, sign and zero
  extension, arithmetic, shifts by immediate and `%cl`, cmp/test,
  setcc, cmovcc, jmp/jcc/call/ret, `rep` string ops, `lock cmpxchg`,
  SSE scalar float/double including conversions, x87 long double)
  plus common extras (`syscall`, `int`, fences, `rdtsc`, `cpuid`,
  `leave`, `pushf`/`popf`, segment push/pop, `imul` three-operand,
  `call symbol` / `call symbol@PLT`, `data16`/`rex64` prefixes).
- Branches are always encoded `rel32` (`jmp` is `E9`, `jcc` is
  `0F 8x`), never `rel8`. This keeps instruction sizes independent of
  symbol values, at the cost of slightly larger `.text` than GNU as.

Not supported, by design or for now: Intel syntax, `.equ`/`.set`
expressions, symbolic displacement with a base register
(`symbol(%rax)`), `.org`, macro directives, and DWARF generation
(`-g` is accepted and ignored). Unsupported input is an error, not
a guess.

## Output object format

ELF64 little-endian `ET_REL`, machine `EM_X86_64`, no program
headers. Sections, in order:

1. `.text`, `.data`, `.bss` (always present, possibly empty), then
   any other input sections in creation order (`.rodata`, `.tdata`,
   `.tbss`, custom `.section` names), then an empty
   `.note.GNU-stack` (so host linkers do not warn about an
   executable stack; the JapOS `ld` may ignore non-alloc sections).
2. One `.rela<name>` per section that has relocations.
3. `.symtab`, `.strtab`, `.shstrtab`.

Section flags: `.text` is `AX`, `.data`/`.bss` are `WA`, `.rodata`
is `A`, `.tdata`/`.tbss` are `WA` plus `SHF_TLS`; `.tbss` and
`.bss` are `SHT_NOBITS`. `sh_addralign` is the largest `.align`
seen in the section (at least 1).

Symbols: index 0 is the null symbol, then one `STT_SECTION` local
symbol per input section, then local symbols, then global and weak
symbols; `sh_info` of `.symtab` is the first non-local index.
`.L.*` labels are kept in the symbol table as locals (GNU as strips
them; keeping them makes the JapOS `ld` simpler and costs little).
A defined label with no `.globl`/`.local`/`.weak` is local; an
undefined referenced symbol is global; `.comm` without `.local` is
a global common. `.type` and `.size` are recorded when present.

## Relocations emitted

All relocations are `RELA` with explicit addends, against the named
symbol itself (never against a section symbol), including for local
and `.L.*` symbols. The JapOS `ld` must therefore resolve
relocations against local symbols by section plus `st_value`, which
it has to do for globals anyway.

| Type | Number | Produced by | Addend |
| --- | --- | --- | --- |
| `R_X86_64_64` | 1 | `.quad symbol+addend`, `movabs $symbol, %reg` | the written addend |
| `R_X86_64_PC32` | 2 | `symbol(%rip)` in any instruction; branch to a symbol in another section or undefined | written addend minus 4 |
| `R_X86_64_PLT32` | 4 | `call`/`jmp symbol@PLT` | written addend minus 4 |
| `R_X86_64_32S` | 11 | `.long symbol`, absolute memory `symbol`, `$symbol` immediate in a 32-bit field | the written addend |
| `R_X86_64_TLSGD` | 19 | `symbol@tlsgd(%rip)` (only in the `-fpic` TLS sequence, which the driver does not emit) | written addend minus 4 |
| `R_X86_64_TPOFF32` | 23 | `$symbol@tpoff` immediate | the written addend |
| `R_X86_64_GOTPCRELX` | 41 | `symbol@GOTPCREL(%rip)` | written addend minus 4 |

Same-section branch targets (including numeric labels) are resolved
by the assembler and produce no relocation. Everything else
symbolic produces exactly one relocation, even when the symbol is
defined in the same file, so the linker sees a uniform picture.

## Decisions the linker phase must honor

- **GOTPCRELX**: chibicc references every undefined function through
  `lea symbol@GOTPCREL(%rip), %rax`, even without `-fpic`. The
  JapOS `ld` is a static linker, so it may either build a GOT with
  one 8-byte slot per such symbol (filled with the symbol address)
  or relax the `lea` to a plain RIP-relative `lea` when it can prove
  the target is defined in the output. The relocation type 41 is
  distinct from `R_X86_64_PC32` precisely so `ld` can tell them
  apart. Note the instruction at the relocation site is a `lea`
  (or possibly `mov` from inline asm); the disp32 field is at the
  relocation offset and the addend is already `-4`.
- **Common symbols**: a global `.comm` is emitted as a real
  `SHN_COMMON` symbol with `st_value` = alignment and `st_size` =
  size, for `ld` to merge across translation units (largest size
  and alignment win) and allocate in `.bss`. A **local** common
  (`.local` + `.comm`, which chibicc emits for `static` tentative
  definitions) is instead allocated by the assembler at the end of
  this file's `.bss`, respecting its alignment, and emitted as an
  ordinary local `STT_OBJECT` symbol in `.bss`. Two translation
  units with a static tentative variable of the same name therefore
  never collide, and `ld` needs no special case for them.
- **TLS**: `.tdata`/`.tbss` sections and `R_X86_64_TPOFF32` are
  assembled faithfully. JapOS has no TLS runtime and no FS base is
  configured for user processes, so `ld` rejects TLS sections and
  TLS relocations with a clear error naming the object, section or
  symbol. The assembler does not block a future TLS runtime.
- **Weak symbols** keep `STB_WEAK` binding for `ld` to resolve with
  the usual rules.

## The linker: ld

`ld.c` is a single-file static linker for x86-64 ELF. The same
source builds for JapOS (`/bin/ld`, through the Makefile like `as`)
and on a Linux host with a plain
`cc -std=c11 -Wall -Wextra -o ld userland/toolchain/ld.c`.

### CLI

```
ld -o hello /usr/lib/crt0.o hello.o -L/usr/lib /usr/lib/libc.a
ld -o out a.o b.o -L/usr/lib -lc
ld --image-base=0x400000 -o out a.o     (host testing)
ld -e main -s -o out a.o                (entry symbol, strip symtab)
ld --version / ld --help
```

The JapOS `cc` driver calls
`/bin/ld -o out /usr/lib/crt0.o <objects> <user -l/-L/-Wl args> -L/usr/lib /usr/lib/libc.a`.
Supported options: `-o`, `-L`, `-l`, `-e`/`--entry` (symbol or
address), `-s`, `--image-base=ADDR` (also `-Ttext-segment=`),
`--version`, `--help`. `-static`, `--start-group`/`--end-group`,
`--gc-sections`, `-z ...`, `-m ...` and `--build-id` are accepted
and ignored; `-shared`/`-pie` and unknown options are clear errors.
The default output is `a.out`, the default entry is `_start`, and
the default image base is `0x8000000000`, where the JapOS loader
maps user programs. On any error the exit status is nonzero and the
output file is removed, so a failed link never leaves a partial or
stale executable behind.

### Inputs

- `ET_REL` ELF64 x86-64 objects from JapOS `as` and from clang
  (`-mcmodel=large -fno-pic`): the `crt0.o`/`libc.a` inventory is
  `.text`, `.ltext`, `.rodata`, `.lrodata*` (including `SHF_MERGE`
  string sections, copied whole without deduplication), `.data`,
  `.ldata`, `.lbss`, with almost exclusively `R_X86_64_64`
  relocations plus `R_X86_64_PC32` from `crt0.o`.
- `ar` archives (GNU long names and BSD `#1/` names; thin archives
  are rejected). Members are extracted only when they define a
  symbol that is currently undefined (strong) or common, and all
  archives are rescanned after every object and at the end until no
  member is added, so member order inside an archive does not
  matter. A weak undefined reference does not extract a member.
- Symbols: globals, locals (relocations against a local resolve in
  its own object, including `.L.*` labels and section symbols),
  weak definitions and weak undefined references (value 0), `ABS`
  symbols, and `SHN_COMMON` globals merged across translation
  units (largest size and alignment win) and allocated in `.bss`.
  A strong definition beats a weak definition and a common; two
  strong definitions are a `multiple definition` error naming both
  objects. Undefined strong symbols are all reported, each naming
  the referencing object. Linker-defined symbols provided when
  referenced: `__bss_start`, `__bss_end`, `_end`, `_edata`,
  `__data_start`, `_etext`, `__ehdr_start` and
  `_GLOBAL_OFFSET_TABLE_`.
- Relocations (`RELA` only): `R_X86_64_NONE`, `64`, `PC32`,
  `PLT32` (resolved directly to the function; there is no PLT in a
  static executable), `GOTPCREL`, `GOTPCRELX`, `REX_GOTPCRELX`,
  `32`, `32S`, `PC64`, `SIZE32` and `SIZE64`. Overflow of a 32-bit
  field is an error naming the relocation, symbol and object,
  never a silent truncation. Any other relocation type is an
  `unsupported relocation` error with type number and name.
- Discarded input: non-allocatable sections, `.note*`, `.comment`,
  `.eh_frame*`, `.debug*` and `.llvm_*` sections, matching the
  `/DISCARD/` rule of `userland/linker.ld`. Allocatable
  `.init_array`/`.fini_array`/`.ctors`/`.dtors` with content are
  rejected, because `crt0` runs no constructors. TLS sections
  (`.tdata`, `.tbss`) and TLS relocations (`TLSGD`, `TPOFF32`,
  `GOTTPOFF`, ...) are rejected with a clear error: JapOS has no
  TLS runtime and does not set up an FS base for user processes,
  so there is no correct static layout for them yet.

### Output layout

One static `ET_EXEC`, entry `_start` unless `-e` says otherwise:

- `PT_LOAD` read/execute at the image base covering the ELF and
  program headers, `.text` (all executable input sections,
  including `.ltext`) and `.rodata` (all read-only allocatable
  sections, including `.lrodata*`).
- `PT_LOAD` read/write on the next page boundary covering `.data`
  (writable progbits, including `.ldata` and `.data.rel.ro`),
  `.got`, then `.bss` (writable `NOBITS`, merged commons and local
  commons) as `memsz` beyond `filesz`. `p_vaddr` is congruent to
  `p_offset` modulo the 4 KiB page size, as the kernel loader
  requires; input section alignment is honored inside each output
  section.
- `PT_GNU_STACK` read/write, non-executable.
- `.got` holds one 8-byte slot per distinct symbol referenced by a
  GOTPCREL-family relocation (globals by name, locals by object),
  filled with the symbol address; the `lea symbol@GOTPCREL(%rip)`
  sequence chibicc emits therefore loads the real address. No
  relaxation is done, which keeps the code path identical for
  defined, weak-undefined (slot 0) and common symbols.
- `.symtab`, `.strtab` and `.shstrtab` plus section headers are
  emitted unless `-s` is given, so host `readelf`/`nm`/`objdump`
  can inspect the result. The output file is made executable.

### ld validation

- Host: `hello.s` assembled by JapOS `as` and linked by JapOS `ld`
  against `crt0.o` and `libc.a` at `--image-base=0x400000` produces
  an `ET_EXEC` whose entry, `PT_LOAD` segments and symbols check
  out with `readelf`/`nm`. It cannot run on Linux, because the
  JapOS libc issues JapOS `int 0x80` syscalls; a freestanding
  assembly program using Linux syscalls, assembled by `as` and
  linked by `ld`, does run on the host and exercises `GOTPCRELX`,
  `PLT32`, `.rodata`, `.data`, `.got` and a common symbol.
  Weak-versus-strong resolution, weak undefined as 0, common
  merging, iterative archive extraction through `-l`, `-s`,
  duplicate-definition, TLS and 32-bit-overflow errors were each
  exercised on the host with clang and `as` objects. Linking the
  nine clang-built chibicc objects plus `crt0.o` and `libc.a` with
  JapOS `ld` at the default base gives a 197 KiB executable with
  the same entry point shape as the `ld.lld`-linked `/bin/chibicc`.
  The chibicc `big.s` sample contains a TLS variable, so linking it
  is rejected with the documented TLS error.
- JapOS/QEMU: inside the guest, `cc hello.c -o hello && ./hello`
  prints `hello, JapOS 42` and exits 7; a two-file program using
  cross-TU calls, merged tentative globals, a static tentative,
  strings, `float`/`double`, a struct, `malloc` and `argv` prints
  the expected values and exits 0; an undefined function fails at
  link time with `ld: undefined symbol missing_fn referenced by
  ...`, exit 1 and no output file. Compiling chibicc's own
  `codegen.c` (44 KiB) with `cc -c` inside the guest also works.
  The full `tools/test_japos.py` suite passes with `/bin/ld` in
  the initrd.

## Validation

- The chibicc samples (`../chibicc/samples/hello.s`, `big.s`)
  assemble to objects whose disassembly matches GNU as instruction
  for instruction (modulo branch displacements, since branches are
  always `rel32`, and RIP-relative fields that GNU as resolves
  locally while JapOS as leaves as relocations). `.data` is byte
  identical. Both objects link with the host linker against the host
  libc and run with the same output and exit status as the
  GNU-assembled versions, including `R_X86_64_GOTPCRELX` resolution
  by the host `ld`.
- Stress: chibicc compiling its own nine source files produces
  about 175k lines of assembly; JapOS `as` assembles all of it with
  no errors. The resulting chibicc, linked on the host, compiles
  and runs programs. (It cannot resolve `#include <stdio.h>` on the
  host because it was compiled against the JapOS libc headers, whose
  `glob_t` layout differs from glibc; the GNU-assembled build fails
  identically. On JapOS the headers and libc match.)

# Assembly emitted by chibicc

Inventory of the assembly text chibicc 90d1f7f emits, compiled from the
samples in `samples/` (hello world and a feature tour) plus chibicc's own
sources compiled by chibicc against the JapOS libc headers (about 174k
lines of assembly), cross-checked against every `println` template and the
cast table in `codegen.c`. This is the input language the JapOS assembler
(`as`, phase 2) must accept. The samples were generated on the host, so
`.file` directives contain host paths; on JapOS they contain JapOS paths.

## General shape

- AT&T syntax, two leading spaces before instructions and directives.
- One statement per line, except cast sequences, which put several
  instructions on one line separated by `;` (for example
  `mov %eax, %eax; cvtsi2sdq %rax, %xmm0`), and inline `asm()` bodies,
  which are copied verbatim from the C source and may contain anything.
- `#` starts a comment to end of line. The only comments chibicc itself
  emits are the float constant annotations, for example
  `mov $1065353216, %eax  # float 1.000000`.
- No size suffixes in general: operand size comes from the registers.
  Explicit suffixes appear only in `movl`, `movq`, `addq`, `movsbl`,
  `movswl`, `movzbl`, `movzwl`, `movsxd`, `cvtsi2sdl/q`, `cvtsi2ssl/q`,
  `cvttsd2sil/q`, `cvttss2sil/q`, and the x87 forms below. A bare `mov`
  with a 32-bit register is a 32-bit move, with a 64-bit register a 64-bit
  move, and so on. `movzb %al, %rax` and `movzx %al, %eax` both appear.
- Immediates are decimal, possibly negative, up to 64 bits
  (`mov $18446744073709551615, %rax` style values appear as signed or
  unsigned decimal). The only symbolic immediate is
  `add $symbol@tpoff, %rax` for thread-local variables.
- Switch statements are compiled as compare/branch chains; there are no
  jump tables, so no `.rodata` tables to assemble.

## Directives

| Directive | Form | Notes |
| --- | --- | --- |
| `.file` | `.file N "path"` | One per input/header file, always emitted. May be ignored. |
| `.loc` | `.loc N line` | Before most statements, always emitted. May be ignored. |
| `.text` | | Before each function. |
| `.data` | | Before each initialized global. |
| `.bss` | | Before each zero-initialized global that is not tentative. |
| `.section` | `.section .tdata,"awT",@progbits` / `.section .tbss,"awT",@nobits` | Only for `_Thread_local` variables. |
| `.globl` | `.globl name` | Non-static functions and globals. |
| `.local` | `.local name` | Static functions/globals and string literals. |
| `.type` | `.type name, @function` / `@object` | May be recorded or ignored. |
| `.size` | `.size name, N` | For initialized objects only. |
| `.align` | `.align N` | N is a byte boundary (1, 4, 8, 16, ...), not a power of two. |
| `.byte` | `.byte N` | All initialized data, including strings and float bit patterns, is emitted byte by byte. N is 0-255. |
| `.quad` | `.quad symbol+addend` / `.quad symbol-addend` / `.quad symbol+0` | Pointer initializers. Addend is always printed with an explicit sign. |
| `.zero` | `.zero N` | `.bss` space. |
| `.comm` | `.comm name, size, align` | Tentative definitions (`int x;`), because the driver passes `-fcommon` by default in chibicc. Emitted even for `static` tentative variables, preceded by `.local`. |
| `.value` | `.value 0x6666` | Only in the `-fpic` TLS sequence below. |

There is no `.rodata`, `.string`, `.word`, `.long`, `.space`, `.equ`, or
`.set` in chibicc output. String literals live in `.data` as `.byte`
sequences under `.local .L..N` labels. Float and double constants are
loaded by moving their bit pattern into `%rax`/`%eax` and then
`movq %rax, %xmm0` / through the stack; they are not in a constant pool.

## Labels and symbols

- Function and global names verbatim: `main:`, `counter:`.
- Local labels: `.L..N` (string literals and unnamed constants),
  `.L.begin.N`, `.L.else.N`, `.L.end.N`, `.L.true.N`, `.L.false.N`, and
  `.L.return.<function>`.
- Numeric local labels `1:` and `2:` with references `1f`, `2f`, `1b`,
  emitted by the unsigned-64 and long-double cast sequences and by atomic
  compare-exchange. The same numeric label is reused many times in one
  file; `1f` means the next `1:` forward, `1b` the previous one backward.
- Symbol references in operands: `symbol(%rip)`, `symbol@GOTPCREL(%rip)`,
  `symbol@tlsgd(%rip)`, `symbol@PLT` (only `__tls_get_addr@PLT`, only
  with `-fpic`), `$symbol@tpoff`, and `.quad symbol+addend`.
- Undefined symbols are simply referenced; there is no extern directive.

## Operand forms

Complete list of operand shapes chibicc emits (plus whatever inline
`asm()` contains):

- Register: `%rax` and friends, see register list.
- Immediate: `$123`, `$-8`, `$symbol@tpoff`.
- Indirect: `(%rax)`, `(%rdi)`, `(%rsp)`, `(%r8)`, `(%rdx)`.
- Displacement + base: `-8(%rbp)`, `16(%rbp)`, `8(%rdi)`, `-24(%rsp)`,
  `3(%rax)`. Displacement is a signed decimal, never symbolic except
  RIP-relative.
- RIP-relative: `symbol(%rip)`, `.L..8(%rip)`, `symbol@GOTPCREL(%rip)`,
  `symbol@tlsgd(%rip)`.
- Segment: `%fs:0` in `mov %fs:0, %rax` (thread-local access, non-PIC).
- Indirect jump/call target: `*%r10`, `*%rax`.
- Bare label: branch targets `je .L.else.1`, `jmp .L.return.main`,
  `je 1f`, `jmp 1b`.
- x87 stack register: `%st(0)` in `fstp %st(0)`.
- There is no scaled-index addressing (`(%rax,%rcx,4)` never appears),
  no absolute addressing (`mov $symbol, %rax` never appears for
  addresses), and no `symbol+offset(%rip)` form.

## Registers

- 64-bit: `%rax %rcx %rdx %rsi %rdi %rbp %rsp %r8 %r9 %r10`.
  `%rbx`, `%r11`-`%r15` are never used by codegen.
- 32-bit: `%eax %ecx %edx %esi %edi %r8d %r9d`.
- 16-bit: `%ax %cx %dx %si %di %r8w %r9w`.
- 8-bit: `%al %cl %dl %sil %dil %r8b %r9b %r10b`, plus `%ah` in the
  long-double cast sequence (`or $12, %ah`).
- SSE: `%xmm0`-`%xmm7`.
- `%rip` only inside RIP-relative operands, `%fs` only in `%fs:0`,
  `%st(0)` only in `fstp %st(0)`.

## Instructions

Observed in the samples (70 mnemonics) and the full set codegen can emit.
Grouped by kind; operand patterns are the ones listed above.

- Data movement: `mov`, `movl`, `movq` (including `movq %rax, %xmm0`),
  `lea`, `push`, `pop`, `xchg` (atomic exchange, `xchg %edx, (%rdi)`).
- Sign/zero extension: `movsbl`, `movswl`, `movzbl`, `movzwl`, `movzb`,
  `movzx`, `movsxd` (register and memory forms).
- Arithmetic: `add`, `addq`, `sub`, `imul` (two-operand), `idiv`, `div`
  (one-operand, divisor in a register), `neg`, `not`, `inc`, `dec`,
  `cdq`, `cqo`.
- Logic and shifts: `and`, `or`, `xor`, `shl`, `shr`, `sar`
  (immediate count and `%cl` forms).
- Compare and set: `cmp`, `test`, `sete`, `setne`, `setl`, `setle`,
  `setb`, `setbe`, `seta`, `setae`, `setp`, `setnp` (byte register
  operand: `%al`, `%cl`, or `%dl`).
- Branches: `jmp`, `je`, `jne`, `jbe`, `js`, `jns`, `jmp *%rax`,
  `call *%r10`, `ret`. Direct `call symbol` never appears: every call
  loads the target address into `%rax` (RIP-relative for defined
  functions, GOT for undefined ones), moves it to `%r10`, zeroes `%rax`
  for variadic calls, and does `call *%r10`.
- String op: `rep stosb` (zeroing local aggregates and va areas).
- Atomic: `lock cmpxchg %edx, (%rdi)` (size variants `%dl/%dx/%rdx`),
  `xchg`.
- SSE scalar: `movss`, `movsd`, `addss`, `addsd`, `subss`, `subsd`,
  `mulss`, `mulsd`, `divss`, `divsd`, `ucomiss`, `ucomisd`, `xorps`,
  `xorpd`, `cvtss2sd`, `cvtsd2ss`, `cvtsi2ssl`, `cvtsi2ssq`,
  `cvtsi2sdl`, `cvtsi2sdq`, `cvtsi2sd` (no suffix, in the unsigned-64
  cast), `cvttss2sil`, `cvttss2siq`, `cvttsd2sil`, `cvttsd2siq`,
  `pxor %xmm0, %xmm0` (unsigned-64 cast).
- x87 (long double): `fldt`, `fldz`, `flds`, `fldl`, `fstpt`, `fstps`,
  `fstpl`, `fstp %st(0)`, `fildl`, `fildll`, `fildq`, `fistps`,
  `fistpl`, `fistpq`, `faddp`, `fsubrp`, `fmulp`, `fdivrp`, `fchs`,
  `fcomip`, `fucomip`, `fadds`, `fnstcw`, `fldcw`.
- Prefixes and pseudo forms: `lock`, `rep`, and in the `-fpic`
  thread-local sequence only: `data16 lea symbol@tlsgd(%rip), %rdi`,
  `.value 0x6666`, `rex64`, `call __tls_get_addr@PLT`. The JapOS driver
  does not pass `-fpic`, so this sequence is out of scope unless the
  user asks for it.

## Relocations the assembler must produce

For an ELF64 relocatable object, chibicc output needs exactly these:

- `R_X86_64_PC32` for `symbol(%rip)` in `lea`/`mov` (addend -4).
- `R_X86_64_GOTPCREL` (or `GOTPCRELX`) for `symbol@GOTPCREL(%rip)`.
  This is emitted for every reference to an undefined function, even
  without `-fpic`, because the function may live in a shared object.
  Undefined variables use plain `lea symbol(%rip)` instead. The JapOS
  linker must therefore either build a GOT for these or relax them to
  `lea`; the assembler should emit a distinct relocation so the linker
  can decide.
- `R_X86_64_PC32` with addend -4 for branch targets in another section
  or undefined; same-section branches resolve in the assembler.
- `R_X86_64_64` for `.quad symbol+addend`.
- `R_X86_64_TPOFF32` for `$symbol@tpoff`, plus `.tdata`/`.tbss`
  sections, if thread-local variables are supported. JapOS has no TLS
  runtime yet; assembling them is possible, linking/running them is a
  separate decision.
- Common symbols from `.comm` (SHN_COMMON with size and alignment),
  including the odd case of a `static` tentative variable, which
  arrives as `.local name` followed by `.comm name, size, align`.

## Calling convention notes for the linker/runtime

- System V AMD64: integer args in `%rdi %rsi %rdx %rcx %r8 %r9`, float
  args in `%xmm0`-`%xmm7`, stack args pushed right to left, `%rax` holds
  the number of vector registers for variadic calls.
- Structs up to 16 bytes pass/return in registers; larger structs use a
  hidden return pointer in `%rdi`.
- Every function has a frame pointer prologue
  (`push %rbp; mov %rsp, %rbp; sub $N, %rsp`) and stores `%rsp` in a
  slot for `alloca`/VLA bookkeeping. The red zone is not used.
- `__va_arg_gp`, `__va_arg_fp`, and `__va_arg_mem` come from chibicc's
  `include/stdarg.h` as static functions in every translation unit that
  includes it; they appear as `.local` functions and must not clash.

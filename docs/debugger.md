# Debugger (jdb) and the debug syscall

JapOS 1.5 ships a small debugger, `jdb`, for user programs, backed by one
new syscall. It is deliberately minimal: breakpoints, single-step,
registers and memory inspection for a child process. There is no DWARF
or source-line information; symbols come from the ELF symbol table.

## Using jdb

```text
jdb [program [args...]]
jdb -x script program
```

Compile a program with the native toolchain (its `ld` keeps `.symtab`),
then debug it by symbol name:

```text
$ cc hello.c -o hello
$ jdb ./hello
jdb - JapOS debugger (./hello, 123 symbols)
Type help for commands.
(jdb) break main
Breakpoint 1 at main (0x8000001234)
(jdb) run
Starting program: ./hello (pid 7)
Stopped by signal 5 at _start (0x8000001000)
(jdb) continue
Breakpoint 1 hit at main (0x8000001234)
(jdb) regs
rip 0x0000008000001234  main (0x8000001234)
...
(jdb) mem main 32
0x0000008000001234: 55 48 89 e5 ...
(jdb) step
Stopped by signal 5 at main+0x1 (0x8000001235)
(jdb) continue
hello
Program exited with code 0
(jdb) quit
```

Commands: `run [args...]`, `break <symbol|address>` (also `b`,
`symbol+offset` and `*0xADDR` work), `delete <n>`, `info breakpoints`,
`symbols [text]`, `step` (`s`), `continue [signal]` (`c`), `regs`,
`set <reg> <value>`, `mem <address|symbol> [len]` (`x`), `kill`,
`detach`, `attach <pid>` (root only), `quit` (`q`), `help`.

On `run` the program stops at its ELF entry point before executing any
instruction, so breakpoints set beforehand are patched in first.
Breakpoints are `int3` (0xCC) patches; continuing or stepping from a
breakpoint restores the original byte, single-steps one instruction and
re-patches. `-x script` reads commands from a file instead of the
terminal, which is how the automated test drives jdb. End of input
kills a still-running target. Ctrl+C is ignored by jdb itself and
delivered to the target, which normally terminates it.

## Syscall interface

Syscall 540, wrapped by libc as `jdbg()` in `<sys/jdbg.h>`:

```c
long jdbg(int request, pid_t pid, unsigned long addr, void *buf, size_t len);
```

| Request | Value | Meaning |
| --- | --- | --- |
| `JDBG_TRACEME` | 0 | Caller declares its parent as tracer. The next `execve` (and every later one) stops at the entry point with SIGTRAP before running. |
| `JDBG_ATTACH` | 1 | Root only: become tracer of `pid` and stop it with SIGSTOP. Fails with `EBUSY` if already traced or already stopped. |
| `JDBG_DETACH` | 2 | Stop tracing; resumes the target if it was debug-stopped. |
| `JDBG_CONT` | 3 | Resume a stopped target; `addr` is a signal to inject (0 for none, SIGSTOP is rejected). |
| `JDBG_STEP` | 4 | Resume with the trap flag set; stops after one instruction with SIGTRAP. `addr` injects a signal as in CONT. |
| `JDBG_GETREGS` | 5 | Copy the stopped target's registers into `struct jdbg_regs` at `buf`. |
| `JDBG_SETREGS` | 6 | Replace registers from `buf`. `rip`/`rsp` must be user addresses; `rflags` is masked to arithmetic flags, DF and TF, with IF forced on. Segment registers cannot be changed. |
| `JDBG_PEEK` | 7 | Read up to 4096 bytes of target memory at `addr` into `buf`; returns bytes read. |
| `JDBG_POKE` | 8 | Write up to 4096 bytes from `buf` to target memory at `addr`; returns bytes written. This is how breakpoints patch read-only text. Copy-on-write pages are broken first; shared pages are refused with `EPERM`. |
| `JDBG_KILL` | 9 | Send SIGKILL and resume the target so it can die. |
| `JDBG_WAIT` | 10 | Block until the target stops (returns the stop signal) or exits (returns 0). Each stop is reported once. Mainly for root attach, where `waitpid` cannot be used. |

Stops are also reported to the parent through the normal
`waitpid(pid, &status, WUNTRACED)` path: `WIFSTOPPED(status)` is true
and `WSTOPSIG(status)` is SIGTRAP for breakpoints, single-step and the
exec entry stop, SIGSTOP for attach, or the faulting signal (SIGSEGV,
SIGILL) when a traced program faults. A faulting traced program stops
instead of dying; continuing with that signal injected kills it,
continuing with 0 re-executes the faulting instruction. For `int3` the
reported `rip` points at the breakpoint instruction itself, not after
it. Each stop is reported by `waitpid` only once.

## Security model

Only the tracer may inspect or control a target, and a tracer is either
the parent that the child declared with `JDBG_TRACEME` (the normal
`jdb run` flow) or root via `JDBG_ATTACH`. Root may also operate on a
target traced by someone else. Nobody else can peek, poke, step or
continue a process: requests fail with `EPERM`. Inspecting requests
(GETREGS, SETREGS, PEEK, POKE) and CONT/STEP require the target to be
in a debug stop (`ESRCH` otherwise), so a running process is never
read or patched underfoot. Memory access is limited to the user
address range. If the tracer exits, its stopped tracees are resumed
and detached rather than left frozen. Tracing is dropped when the
target execs a setuid/setgid binary, unless the tracer is root.
Children forked by the target are not traced.

## Limits

- One tracer per target, one target per jdb session.
- No attach by non-root users, and no attaching to a process that is
  already stopped or blocked uninterruptibly in the kernel; attach
  stops the target when it next delivers SIGSTOP.
- No DWARF, no source lines, no variable inspection, no watchpoints,
  no reverse execution, no thread support (JapOS tasks are processes).
- Symbols need `.symtab` in the target ELF. Programs built with the
  native `cc`/`ld` and the system binaries keep it; stripped binaries
  can still be debugged by raw address.
- Single-stepping over a syscall stops after the `int 0x80` returns to
  user mode; there is no syscall tracing.
- While the target runs under `continue`, jdb blocks in `waitpid`;
  there is no asynchronous interrupt command. Ctrl+C goes to the
  target.
- Breakpoints in shared mappings cannot be patched (`EPERM`).
- Signals other than SIGSTOP, SIGTRAP and synchronous faults are
  delivered to the target normally; the debugger does not intercept
  signal delivery. Continuing from a raw `int3` byte that is not a
  jdb breakpoint re-executes it; move `rip` past it with `set` first.
- If the target execs a new image it stops at the new entry point and
  jdb re-patches its breakpoints there.

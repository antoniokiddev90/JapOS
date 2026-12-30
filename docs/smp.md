# SMP

JapOS boots application processors (APs) and runs user processes in parallel
on multiple x86_64 cores. Kernel execution itself is serialized by a big
kernel lock (BKL), described below. CPU-bound userland therefore scales with
core count, while syscalls, interrupts and kernel threads take turns.

## Discovery and AP boot

- The Multiboot2 ACPI tags (14 and 15) provide the RSDP. If GRUB does not
  provide one, the kernel scans the legacy BIOS area for `RSD PTR `.
- RSDT or XSDT is walked to the MADT (`APIC`) table. Enabled processor
  entries (type 0, and x2APIC type 9 when present) give the APIC IDs, and the
  MADT local APIC address is used, including the type 5 override.
- If ACPI discovery fails, a legacy MP table (`_MP_` / `PCMP`) is tried.
- With one CPU, or no usable table, the kernel stays single-core and does not
  enable the local APIC. `-smp 1` behavior is the previous behavior.
- Up to 16 CPUs are supported. The BSP is CPU 0; APs follow MADT order.
- Each AP gets its own idle task, 32 KiB kernel stack, GDT and TSS. The IDT
  is shared and read-only after boot. Per-CPU state lives in `cpus[]` and is
  reached through the GS base, swapped with `swapgs` on user/kernel
  transitions, so `current_task` and `need_resched` are per-CPU.
- APs start with INIT/SIPI to a real-mode trampoline copied to physical
  `0x8000`. The trampoline enters protected mode, then long mode on the boot
  page tables, switches to the AP idle stack and calls `smp_ap_entry`, which
  loads the per-CPU GDT/TSS, the shared IDT, FPU/SSE defaults and the local
  APIC, marks the CPU online and enters the idle loop.
- APs are started late in `kmain`, after init and the network thread exist,
  while the BSP holds the BKL, so no AP can run a task before boot finishes.

## Interrupts and timers

- The legacy PIC and PIT stay on the BSP in virtual-wire mode (LAPIC LINT0
  is ExtINT). Device IRQs, keyboard, mouse, serial and the 1000 Hz global
  tick therefore arrive on CPU 0 exactly as before. Sleep, alarm and
  `tick_count` semantics are unchanged.
- Each AP uses its local APIC timer in periodic mode at a calibrated
  1000 Hz (vector `0xf0`) for preemption of the task running on that core.
  Calibration measures the LAPIC countdown against PIT periods on the BSP.
- Vector `0xf1` is the reschedule IPI, `0xf2` the TLB shootdown IPI, `0xf3`
  the panic halt IPI and `0xff` the LAPIC spurious vector.
- Idle APs mask their LAPIC timer and halt with interrupts enabled
  (`sti; hlt`). A reschedule IPI wakes them when work appears, so idle cores
  do not spin or take periodic timer interrupts. The BSP idle loop halts and
  is woken by the PIT and device IRQs as before.

## Locking design

The existing kernel has no internal locking: the heap, PMM, VMM, console,
VFS, pipes, IPC, network stack, drivers, signal and wait state all assume one
kernel executor. Rather than sprinkle locks through subsystems that were not
designed for it, SMP uses a deliberately delimited big kernel lock:

- The BKL is held whenever a CPU executes kernel code on behalf of a task,
  a kernel thread or an interrupt, and released before returning to user
  mode or halting in idle.
- `interrupt_dispatch` acquires the BKL before any exception, IRQ or syscall
  handler touches shared state, and releases it after the handler, including
  after a possible schedule and signal delivery.
- Ownership is tied to the task, with a per-task recursion depth for nested
  interrupts in `sti` regions of kernel threads. `schedule()` transfers the
  token to the incoming task; a task that blocks in the kernel keeps its
  depth and resumes holding the lock on whichever core picks it up. New
  tasks start with depth 1, matching the kernel entry frame they first run
  in; user and fork-child entry release it before entering ring 3.
- Wakeup paths (`task_wake`, `signal_send`, timer wakeups, fork, schedule
  and BKL release) send a reschedule IPI to an idle core when a ready task
  exists, or to a core running a much lower priority task.
- The only kernel code that runs without the BKL is the idle loop outside
  scheduling, the AP trampoline before the CPU is online, the BKL spin loop
  itself, TLB shootdown and panic IPI handlers, and panic output after other
  cores have been halted. The BKL spin loop services pending shootdown and
  panic requests, because a spinning CPU has interrupts off and could
  otherwise deadlock the shootdown sender.
- Panic sends the halt IPI to all other online cores before printing.

Consequences, honestly stated: syscalls and kernel work do not run in
parallel, a long syscall delays kernel entry on other cores (their user code
keeps running), and the BKL spin is not fair. User processes that compute
without entering the kernel run truly in parallel, which is what `smpbench`
measures. Fine-grained locking is future work per subsystem, starting with
the heap and VFS if syscall parallelism becomes the bottleneck.

## Scheduler

- One global task list, as before. A task is `READY`, `RUNNING` on exactly
  one core, `BLOCKED`, `STOPPED` or `ZOMBIE`; only `READY` tasks are picked,
  so a task never runs on two cores at once.
- Picking keeps the existing priority and aging rules, with a tie-break
  preference for the core the task last ran on. Idle cores steal the best
  ready task through the wakeup IPI path, which is the load balancing
  mechanism; there are no per-core runqueues to rebalance.
- Each core has its own idle task (pid 0). Timeslices are enforced by the
  PIT on CPU 0 and by the LAPIC timer on APs.
- FPU/SSE state is saved and restored per task on every context switch
  (`fxsave`/`fxrstor`), so a task keeps its floating point state when it
  migrates. APs initialize `fninit` and MXCSR like the BSP.
- `schedule()` always reloads CR3, even when the incoming address space
  pointer compares equal to the outgoing one. This flushes stale user TLB
  entries on migration and after address space destruction and reuse.

## TLB shootdown

Each user address space is owned by exactly one task, and that task runs on
one core at a time under the BKL, so user mappings changed by the owner
(mmap, munmap, mprotect, brk, copy-on-write faults) cannot be in use on
another core; the unconditional CR3 reload on context switch covers
migration. Shootdown IPIs are still sent for changes that can affect other
cores:

- kernel address space map, unmap and flag changes, including the LAPIC
  MMIO mapping;
- fork, where parent pages become copy-on-write read-only;
- address space destruction, before its pages are freed and reused.

The shootdown handler reloads CR3 and acknowledges without taking the BKL.
If threads sharing an address space are added later, user mapping changes
must shoot down as well.

## Observability

- `/proc/cpuinfo` lists every present CPU with its APIC ID and online flag.
- `/proc/stat` has aggregate and per-CPU user, kernel and idle tick lines,
  plus running and blocked counts. `/proc/uptime` reports total idle time
  across cores.
- `/proc/smp` shows present and online counts and, per CPU, the current
  pid and name, tick accounting, timer and reschedule IPI counts, shootdown
  count and BKL spin count, plus the current BKL holder pid.
- `/proc/<pid>/status` adds `Processor` (last core) and `CpuTicks`.

## Validation

Build and boot with four cores, then repeat with one core to check for
regressions:

```sh
make iso
qemu-system-x86_64 -m 256M -smp 4 -cpu qemu64,+rdrand,+rdseed \
  -cdrom build/japos.iso -serial stdio -display none \
  -netdev user,id=net0 -device e1000,netdev=net0,mac=52:54:00:12:34:56
```

Expected serial output includes `smp: acpi-madt found 4 cpus`, one
`smp: cpu N online` line per AP and `smp: 4 of 4 cpus online`. With
`-smp 1` it prints `smp: 1 cpu online` and boots as before.

In the shell:

```sh
cat /proc/cpuinfo
cat /proc/smp
cat /proc/stat
smpbench 1
smpbench 4
smpbench 4
cat /proc/smp
```

With `-smp 4`, `smpbench 4` should take roughly the same wall time as
`smpbench 1` for the same per-worker iteration count, and `/proc/smp`
should show user ticks spread across cores. With `-smp 1`, `smpbench 4`
takes about four times `smpbench 1`. Also exercise fork, wait, signals,
pipes, IPC, networking and the desktop under `-smp 4`, since those paths
now cross cores through the BKL and wakeup IPIs.

## Known limits

- Kernel execution is serialized by the BKL; see the locking section.
- Device IRQs are delivered to CPU 0 only. Interrupt balancing through an
  IOAPIC is not implemented.
- AP startup reuses one trampoline page sequentially. An AP that does not
  come online within the timeout is left offline; a pathological late start
  after the next AP reuses the trampoline slots is not defended against.
- More than 16 CPUs in the MADT are ignored.
- x2APIC mode is not enabled; APIC IDs above 255 cannot be addressed by
  IPI, although their MADT entries are parsed.

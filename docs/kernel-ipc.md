# JapOS kernel IPC, mouse and video group

Foundation for the window manager and graphical apps. The WM listens on a
named IPC service, each app connects and gets its own bidirectional message
channel, and the WM reads mouse events from `/dev/mouse` and keyboard input
from the console, multiplexing everything with `poll`.

## IPC model

Message-oriented channels between two user processes, exposed as file
descriptors. Message boundaries are preserved: one `ipc_send` is one
`ipc_recv`, and plain `read`/`write` on an endpoint fd also send and receive
exactly one message. Endpoints work with `poll` and `select`, `dup`, `fork`
and close-on-exec like other fds.

Two ways to get a channel:

- Named service: the server calls `ipc_create("ui", flags)` and gets a
  listen fd, then `ipc_accept` per client. A client calls
  `ipc_connect("ui", flags)` and immediately gets its endpoint; the
  connection waits in the service backlog (16) until accepted. This is the
  WM pattern: one listen fd, one endpoint fd per app.
- Anonymous pair: `ipc_pair(fds, flags)` creates two connected endpoints,
  for two processes that already share fds through `fork`.

Service names are 1 to 63 characters from `[A-Za-z0-9._-]`. Creating a name
that already exists fails with `EADDRINUSE`. Connecting to a missing service
fails with `ECONNREFUSED`. By default only the owner uid (or root) may
connect; `IPC_PUBLIC` at create time allows any uid. `/proc/ipc` lists live
services with owner uid, owner pid, public flag and pending connections.

## Limits and semantics

- Maximum message size is 16384 bytes (`IPC_MAX_MESSAGE`). Larger payloads
  must be split by the sender. `ipc_send` above the limit fails with
  `EMSGSIZE`. `ipc_recv` with a buffer smaller than the next message fails
  with `EMSGSIZE` and does not consume the message, so the caller can retry
  with a bigger buffer. Zero-length sends fail with `EINVAL`, so a `ipc_recv` return of 0 always means EOF.
- Each direction queues at most 32 messages and 256 KiB
  (`IPC_QUEUE_MESSAGES`, `IPC_QUEUE_BYTES`). A blocking send waits for space;
  a nonblocking send (`IPC_NONBLOCK` at creation or `IPC_MSG_DONTWAIT` per
  call, or `O_NONBLOCK` via `fcntl`) fails with `EAGAIN`.
- `ipc_recv` blocks while the queue is empty and the peer is open.
  `IPC_MSG_PEEK` copies the next message without consuming it.
  `ipc_recv_from` also reports the sender pid.
- Closing an endpoint (explicitly or by process death) discards its unread
  incoming queue, wakes the peer, makes the peer's `ipc_recv` return 0 once
  its queue is drained, makes sends fail with `EPIPE`, and reports
  `POLLIN | POLLHUP` in `poll`. Closing a listen fd removes the service
  name, drops pending connections (their clients see EOF) and makes further
  connects fail with `ECONNREFUSED`. Already accepted channels are
  unaffected.
- `poll` on an endpoint reports `POLLIN` when a message is queued or the
  peer closed, `POLLOUT` when the outgoing queue has space. `poll` on a
  listen fd reports `POLLIN` when a connection is pending.
- Blocking calls return `EINTR` when a signal is pending.

## Syscalls

All JapOS-specific numbers, through `int 0x80`, wrapped by `<sys/ipc.h>`:

| Number | Call | Arguments |
| --- | --- | --- |
| 500 | `ipc_create` | name, flags |
| 501 | `ipc_connect` | name, flags |
| 502 | `ipc_accept` | listen fd, flags |
| 503 | `ipc_pair` | fds array, flags |
| 504 | `ipc_send` | fd, buf, len, flags |
| 505 | `ipc_recv` | fd, buf, len, flags, sender pid pointer or NULL |

Flags: `IPC_NONBLOCK` (1), `IPC_CLOEXEC` (2), `IPC_PUBLIC` (4, create only),
`IPC_MSG_DONTWAIT` (1), `IPC_MSG_PEEK` (2). The kernel now implements 98
system calls. `getgroups` (115) and `setgroups` (116) use the Linux numbers.

Example server and client:

```c
#include <sys/ipc.h>
int listen_fd = ipc_create("ui", IPC_PUBLIC);
int client = ipc_accept(listen_fd, 0);
char buf[4096];
ssize_t count = ipc_recv(client, buf, sizeof(buf), 0);
ipc_send(client, buf, count, 0);
```

```c
#include <sys/ipc.h>
int fd = ipc_connect("ui", 0);
ipc_send(fd, "hello", 5, 0);
```

`ipctest` exercises pairs, named services, poll, limits, nonblocking queues
and close semantics between forked processes, and prints one line per check.

## Mouse

PS/2 mouse or touchpad on the second 8042 channel, IRQ12. The i8042 driver
configures the controller command byte, resets the device with real-time
waits, probes for Synaptics and Elantech touchpads, tries IntelliMouse wheel
mode (sample rates 200, 100, 80, then device id 3 or 4), enables reporting,
and falls back to plain 3-byte packets. Boot without a mouse logs the failure
and continues; every controller wait is bounded. A 1 kHz polling fallback
dispatches pending bytes if interrupt delivery is broken on real hardware.
See `docs/i8042.md`.

Events are read from `/dev/mouse` as fixed-size `struct mouse_event`
records from `<sys/mouse.h>`: absolute `x`/`y` clamped to the framebuffer
(1024x768 by default, starting centered), raw `dx`/`dy` deltas (`dy` is
positive when moving up, PS/2 convention; `y` already accounts for it),
`buttons` bitmask (`MOUSE_BUTTON_LEFT` 1, `RIGHT` 2, `MIDDLE` 4), `wheel`
steps (positive up) and `time_ms` boot timestamp. A read must fit at least
one whole event and returns as many queued events as fit. The queue holds
128 events and drops the oldest on overflow. Reads block by default,
`O_NONBLOCK` returns `EAGAIN`, and `poll` reports `POLLIN` when events are
queued, so the WM never busy-waits. `ipctest mouse` waits for and prints
events.

## Video group

Group `video` has gid 44 in `/etc/group`, with `root` and `user` as members,
so the normal login can run the UI. Login loads supplementary groups from
`/etc/group` (`setgroups` before `setgid`/`setuid`), the kernel checks
supplementary groups in file access, and `execve` honors setuid/setgid file
bits.

`/dev/mouse` is `root:video` mode `0660`: only root and video members can
open it, everyone else gets `EACCES`. The `japos-ui` binary ships in the
initrd as `root:video` mode `2755` (setgid), so the WM process runs with
effective gid `video` even if started by a user outside the group, while
apps keep the user's own credentials and talk to the WM over IPC. When the
WM replaces `japos-ui`, its binary must keep the same owner, group and mode
in `mkinitrd.sh`.

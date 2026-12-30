# Games

JapOS games come in three sizes: the base desktop games, the
`term-games` package of terminal games, and the larger `jap-games`
package. Every game has score, win and lose screens where it makes
sense, pause and restart, and short synthesized sound effects that
stay silent without audio hardware.

## Base desktop games

`snake`, `tetris` and `pong` are complete keyboard/mouse games in
`/usr/apps`, launched from the desktop or the start menu, with
score, pause and restart.

## term-games

```sh
pkg install term-games
term-games
```

20 fullscreen terminal games with a menu, scores and high scores.
They run in the text console (and in the Terminal app within its
pipe limits; the fullscreen console is the intended home).

![term-games menu](images/term-games.png)

## jap-games

The larger games ship as a separate package so the base system
stays small:

```sh
pkg install jap-games
jap-games            # launcher
```

Or run a game directly:

- **Jap Jump** (`jap-platformer`): three platform levels with
  camera, enemies, spikes, coins, hearts and lives.
- **Jap Racer 3D** (`jap-racer`): a TinyGL circuit race against five
  rivals over three laps, with position, lap times and a podium
  finish.
- **Jap Defense** (`jap-defense`): tower defense with three tower
  types, upgrades, selling, ten waves and a boss.
- **Jap Quest** (`jap-rpg`): a village role playing game with NPC
  dialog, a five crystal main quest, side quests and sword combat.

Every `jap-games` game also has a headless `--selftest` mode that
plays the real logic to a finish, which is how they are validated
in QEMU without a display. The racer uses TinyGL, so it presents
through VirtioGPU when available and falls back to CPU rendering
otherwise; see [SDK: Lua and C](09-sdk-lua-c.md).

## Writing your own

`jap-lua` (in `jap-sdk`) is the quickest path to a windowed game:
drawing, widgets with callbacks and events are built in. In C,
libgui delivers mouse and keyboard events with `gui_poll_event`
timeouts for game loops, TinyGL covers OpenGL-style 3D, and SDL2
covers the SDL programming model with a software renderer. See
[SDK: Lua and C](09-sdk-lua-c.md) and
[`docs/gui-ipc.md`](../gui-ipc.md) (timers and games section).

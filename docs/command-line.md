# Launcher command line

Every option PKPal's launcher takes. Started with no options it opens its window. The options below are for shortcuts, scripts and terminals.
`PKPal --help` prints a short version of this page.

The program is `PKPal` in the folder you extracted on Linux, `PKPal.exe` on Windows, and inside the app on macOS. The examples use `PKPal`.

## Modes

One mode per start. Without one, the window opens.

| Mode | What it does | Exit code |
|---|---|---|
| *(none)* | Opens the launcher window. With `--profile <name>` it opens with that profile selected; Play is as always. | |
| `--play` | Starts the game with your settings, without the window, after the same checks as Play. Waits for the game to close. | the game's exit code; 1 if it could not start |
| `--set-up` | Builds the game and its shaders from your game files, without the window. Prints `progress <0..1> <text>` lines. | 0 done, 1 failed (the reason is the last line) |
| `--host` | Runs the Link Play relay alone, no window, until Ctrl+C. Listens on port 47610 by default. | 0; 1 if it cannot listen there |
| `--help` (`-h`) | Prints the options. | 0 |
| `--version` | Prints the version. | 0 |

Every mode exits with 2 when an option is wrong or unknown.

`--play` and `--set-up` never check for launcher updates. A shortcut that uses them stays on its version until you update in the window
(the shortcuts **Add to Steam** makes open it).

## Options

| Option | With | What it does |
|---|---|---|
| `--game <dir>` | `--play`, `--set-up` | The game folder for this start. Without it, the launcher's usual game folder. Quote paths with spaces. `--game=<dir>` works too. |
| `--profile <name>` / `--profile=<name>` | `--play`, *(none)* | Plays that profile's save, or, without `--play`, opens the window with it selected. The name as on the **Saves** page, in any case: `--profile jake` plays "Jake". The profile's id works too, and goes before a name that looks like one. Quote names with spaces. The profile stays selected afterwards, as when you pick it in the window. A name that matches no profile prints the profiles there are (the window shows it). Refused while the game is running. |
| `--dump=<file or folder>` | `--set-up` | The game files: a decrypted `.nup` or `.nx` package, or a dump folder. Remembered, so later runs can leave it out. |
| `--dlc=<.nsp file>` | `--set-up` | Kept for later: an add-on (DLC) as a file of its own is not taken yet, and Set up stops with a message. Use a package or dump folder that has the add-on in it, and leave this out. |

## Relay options (`--host`)

| Option | What it does |
|---|---|
| `--listen <IPv4>[:<port>]` | The address to listen on (default `0.0.0.0:47610`). |
| `--port N` | The port only (default 47610). |
| `--no-udp` | No relay UDP: game datagrams stay on the TCP links. |
| `--password TEXT` | Players must have the same password set to connect. Without it: anyone who can reach the relay. |
| `--rooms N` | Rooms open at once (64). |
| `--links N` | Connections in all (256). |
| `--per-ip N` | Connections from one address (24). |
| `--stats S` | A counters line every S seconds (60; 0: never). |
| `--quiet` | No log lines. |

An option the relay does not have is named and ignored, so older shortcuts and service files keep working.

## Examples

**One shortcut per player.** Make the players in the launcher first (**Saves**). `PKPal --profile Jake` opens the window with that player
selected, and you press Play.

For shortcuts that start the game straight away, without the window, make one each:

```text
PKPal --play --profile Jake
PKPal --play --profile "Mary Jane"
```

In Steam: **Add a Game > Add a Non-Steam Game**, pick the launcher file, then in the shortcut's **Properties > Launch Options**
write `--play --profile Jake`. Make one shortcut per player.

On Windows: right-click the launcher, **Create shortcut**, then in its **Properties > Target** add ` --play --profile Jake` after
the closing quote.

**Set up from a script:**

```text
PKPal --set-up --dump="D:\Games\game.nup"
```

**A relay on a server:**

```text
PKPal --host --listen 0.0.0.0:47610 --stats 60
```

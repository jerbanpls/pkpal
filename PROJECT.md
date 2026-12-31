# PROJECT.md

The guide to working on PKPal: what the project is, how the code is laid out, the rules, and how to add things without breaking the
structure. It is shared in the repository so every contributor, and every AI assistant they use, works from the same rules. Read it
once fully before your first change, then read the area you touch again before each task. Fetch first (`git fetch origin`) and read
it as it is on the branch you work on (section 6.4).

**Order of rules:** the owner's global rules (the standing rules the owner gives every assistant, in every project) come first.
This file adds the rules for this project and may not weaken them. Section 6 (Owner rules) is the most important part of this file.

"The owner" or "the repo owner" in this file means `jerbanpls`, the sole owner of this repository. Decisions are the owner's. No other
person's rules, review or approval is needed for anything here.

PKPal is based on **Recompia**, the old upstream project, at version 0.25.10. Credit for the recompiler, the runtime and the
Android app goes to Recompia's authors; their licence and copyright lines stay as they are (`LICENSE`, `CREDITS.md`). The
desktop launcher is PKPal's own. Systems: **Linux, Android, Windows and macOS** (owner, 2026-12-22). Linux and Android are the ones
tested; Windows and macOS are built and released as untested.

Sections marked **(wave 3)** describe a refactor upstream had planned that may not have landed in this copy; check the code before
relying on them.

---

## 1. The main rule

> Always build code cleanly, modularly, and with proper architecture and separation of concerns. Never simply bolt on a feature because
> it was asked for. If you can't find an easy way to build it naturally, and you'd recommend a refactor to make the whole thing cleanly,
> stop your work ahead of time and say so.

What that means in practice:

- **Find the natural home first.** Section 4 lists where each kind of thing goes. If a change has an obvious home, build it there with
  the mechanisms that already exist (section 5).
- **If it has no natural home, stop.** Do not add a special case, a second copy, a global, or a flag in a file that is about something
  else. Write down what was asked for, why it does not fit, the refactor you recommend, its rough size, and what it would touch, and
  bring it to the owner. Wait for the answer. A stopped task with a clear proposal is a good result; a bolted-on feature is a failed
  one.
- **Leave the area no worse.** If you find debt while working, note it in the PR or the handoff so it can be tracked.
- **Small and clearly right fixes go in their own commit**, separate from a move or split, so each can be read on its own.

## 2. Hard rules (never break these)

**Extras and repository checks: see section 6.**

**Public text** (commits, PRs, issues, comments, CHANGELOG, releases, test strings):

- Never share AI chat sessions: no session links, `Claude-Session:` trailers, session IDs or chat excerpts, even if a template adds them.
- No model names. No co-author trailers or "Generated with" lines for any AI tool. Commits carry only the owner's identity.
- No personal names, PC host names, `.local` domains or LAN IPs. Git identity comes from the repository's git config; never pass
  `-c user.*`.
- Never write test status ("not tested", "compile only", "not confirmed") in public text. What was not verified goes to the owner
  privately.
- Modding and reverse-engineering notes stay in `modding-docs/` (git-excluded here) or the owner's private notes, never in a public
  `docs/`.

**Reverse engineering: record every mapping, every time.**

- Whatever the task, anything you reverse-engineer (an address, offset, struct field, function, vtable, data table, message,
  behaviour) is written into the owner's private mappings (`modding-docs/`, a clone of a private repository on `jerbanpls`, or the
  project's `private/` notes), **even when the current task does not use it**. Something mapped once and not written down is lost;
  the map is what makes the next task fast. This includes what sub-agents find: brief them to record it, or record it from their
  report.
- One entry per item, how sure you are, short evidence. Raw run output (screenshots, dumps, saves, logs, traces) stays local and out
  of git.

**Repository:**

- Never commit game data: `/game/`, `/work/`, `*.nso`, `exefs/`, `romfs/` are git-ignored. Add files by path, never `git add -A` blindly.
- Game-specific code lives only in `recomp/games/pkp/` and `runtime/games/pkp/`. Everything else is shared (nxrecomp, nxrt) and must
  know no game: no game name, no `pkp.ini`, no game addresses, no texture ids, no game-tuned thresholds. Shared code asks the game
  through `nxrt/game.h` (`game::info()`) or an interface the game registers.
- Keep each file's line endings (some are CRLF). Use an editor that keeps them; check with `git ls-files --eol` before committing.
- Remove a worktree with `git worktree remove`, never by deleting the folder.

**Testing and the PC:**

- AI agents never start the game, a launcher or any test window on the owner's desktop, and never move the real mouse or type real
  keys, without the owner's yes at that moment (section 6.9).
- The runtime has no unit tests (removed on purpose). Do not add any. The launcher's Rust tests and JS checks are kept and must pass.
  Exception: the co-op test kit (testtools builds only: the game-side bridge in `runtime/games/pkp/test/`, channel impairment,
  `COOP_MUT_IF` twins, `tools/coop-test/`, `tools/coop-flight/` tests). It is run by a person, never by an agent.
- Never run `cargo test` with `NXRT_FS_SAVE_DIR` set (it may point at real saves): clear it first.

**Players' settings:**

- Every new setting or rebind needs a working row in the game's own Settings screen. The F1 menu is being phased out.
- A feature that overrides a player's own setting (frame cap, resolution, aspect, quality) defaults OFF. That is not an extra.
- Extras (gameplay mods, cheats, achievements) are off until the player switches them on (6.1).
- An old `controls.ini` / `pkp.ini` must keep loading: a removed key is skipped silently (`retired_*`), a renamed one is migrated
  (`replaced_act`), never an error.

## 3. What the project is

Static recompilation of the cozy life-simulation and sandbox builder with fantastical creatures (Switch 2, program
`0400A3A01EE4C000`, v3.0.0 only; a 2.0.1a dump is recognised and the
player is told to update the game), played natively on Windows, macOS, Linux (desktop and handhelds) and on Android phones. The player supplies their own dump;
nothing from the game ships with the project.

Repository: `jerbanpls/pkpal` (private until the owner publishes it), branch `main`. It is its own line: no PRs go to other projects unless
the owner asks for that exact one. The old upstream is a fetch-only remote named `theirs` (section 6.11).

| Folder | What | Game-independent? |
|---|---|---|
| `recomp/nxrecomp/` | Python AArch64 to C++ lifter | yes |
| `recomp/games/pkp/` | the game's lifter config (`config.py`, `main.sites`) | no |
| `runtime/` (except `games/`) | nxrt: C++20 runtime: kernel, services, NVN on Vulkan, play mode | yes |
| `runtime/games/pkp/` | the game layer: hooks, mods, game settings | no |
| `game-build/` | links the game and its runtime (`libpkp_rt.so` on Linux and Android); `release_b/` is the player-side setup; `android/` is the Android app (Gradle) | no |
| `launcher/` | the desktop launcher: a Rust program with an egui window (`app/`), its texts (`i18n/`), plus `relay/`, `world-relay/` and `cloud-gateway/` | no (it is this game's launcher) |
| `tools/` | shader translator (.NET 10), textures, tiling, i18n, scripts | mostly |
| `flake.nix`, `nix/` | Nix package and development shell for Linux | yes |

## 4. Architecture map: where things live

### 4.1 Runtime (`runtime/`)

Public headers are `runtime/include/nxrt/*.h`. A shared helper exists once; use it, never copy it:

| Need | Use |
|---|---|
| Log | `NXLOG_I/W/E/D(tag, ...)` from `nxrt/log.h` (all levels gated by one `NXLOG_AT` macro) |
| Trim, lower, split, number parsing | `nxrt/text.h` |
| High-resolution time | `nxrt/qpc.h` |
| A counter or timer shown in diagnostics | `GaugeHook` in `nxrt/gauge.h` |
| Socket start-up (a no-op off Windows) | `ensure_winsock()` in `src/net/win_sock.h` |
| "Is the host kernel Linux?" (natively, or under Wine) | `host_is_linux()` in `nxrt/host_device.h`; ask the kernel or driver, never "is this Wine" |
| "Which machine is this?" (handheld, Steam Deck) | `host_is_handheld()`, `host_is_steam_deck()` in `nxrt/host_device.h` |
| Ini value or env override | `nxrt/config.h` (`config_get_*`; env `NXRT_<SECTION>_<KEY>` wins) |
| A fact about the game (name, log file, ini file, defaults) | `game::info()` in `nxrt/game.h` |
| Hook a guest address | `nxrt/hooks.h` (in the game layer: always through a `HookSet`) |
| Vulkan object boilerplate | `src/gfx/extras/vk_make.h` |
| FNV-1a | `src/gfx/nvn/nvn_fnv.h` (persisted hashes must not change) |
| A short message over the game's picture | `nxrt/notices.h` (drawn by the overlay; one per source) |
| A screenshot of the next presented frame, from code with no renderer | `nxrt/screenshot.h` (play mode registers the provider) |

Source tree (`runtime/src/`), one job per file; the name says the job:

- `core/` start-up, dispatch, hook engine, module loading. `kernel/` SVCs split by area (`svc_memory`, `svc_thread`, `svc_ipc`, ...),
  scheduler, sync. `mem/`, `loader/`, `eh/`, `ipc/`, `diag/`, `media/`, `timestep/`.
- `services/` one HLE service family per file group: `network_*` (bsd, dns, nifm, ssl, social, cloud), `ldn_*` (local play: LAN,
  relay, Link Play), `misc_*` (aoc, nfc, olsc, system, ...), `audio_*`, `hid*`, `fs*`, `vi_*`, `am`, `acc`, `time`.
  `*_internal.h` headers are for that family's files only.
- `net/` sockets, virtual network, relay wire format, lobby.
- `gfx/nvn/` NVN on Vulkan. `api_*.cpp` are the guest-facing NVN entry points. The command replay is `nvn_replay.cpp` (the loop) plus
  `nvn_replay_{pass,textures,compute,bind,upscale,query,draw,trace}.cpp`, sharing `nvn_replay_internal.h`. GPU textures are
  `nvn_gpu_texture.cpp` plus `_upload`, `_readback`, `_sparse`, `_views`, `_debug`. Pipelines: `nvn_pipeline.cpp`, `nvn_gpl.cpp`.
  Present: `nvn_present*.cpp`.
- `gfx/extras/` what the game never asked for: HDR (`hdr_*`), upscalers (`fsr1_*`, `nis_*`, `temporal*` for FSR3/DLSS/XeSS),
  low latency, output pass, overlay compositing.
- `gfx/play/` play mode, the host side of playing the game:
  - settings file: `play_config.cpp` (reader), `play_config_apply.cpp` (one setter per key), `play_config_format.cpp` (writer),
    `play_config_migrate.cpp` (defaults revisions), `play_config_io.cpp` (disk); types in `play_types.h`
  - frame: `play_engine`, `play_frame`, `play_frame_cap`, `play_events`, `play_window`, `play_display`, `play_startup`, `play_state`
  - input: `pad_map`, `pad_orient`, `play_vpad`, `prompts`, `prompt_resolve`
  - F1 menu: `play_ui.cpp` (frame and tabs) plus one file per page (`play_ui_controls`, `_display`, `_graphics`, `_audio`, `_about`)
  - the boundary to the game layer: `play_game.h` (`GamePlay`, `GameHost`, `GameFrame`)
- `gfx/overlay*.cpp` on-screen overlay: HUD, diagnostics, on-screen keyboard, quit prompt (`overlay_impl.h` shared).

### 4.2 Game layer (`runtime/games/pkp/`)

One module per feature, in four folders: `core/` (the base every module builds on), `input/`, `render/`, `ui/`, plus `test/`
(test-only probes, never in a release). The pieces every module builds on:

| File | What it is |
|---|---|
| `core/pkp_feature.h` | `Feature`: what a module declares (install, remove, frame, game_frame, settings_changed, status_text) |
| `core/pkp_game.cpp` | **the feature registry**: one ordered table (`kEntries`), with a comment saying why each order constraint exists. Each row is `mod(feature, switch...)` (a gameplay mod, named with its switches) or `extra(feature)` (a mod without a switch of its own) or `port(feature)` (part of running the game on this platform); a compile-time check makes every mod switch belong to exactly one `mod()` row |
| `core/pkp_hook_set.h` | `HookSet`: every hook a module adds; the registry removes them all at stop |
| `core/pkp_settings.h` + `core/pkp_settings_table.h` | **every `[pkp]` ini key declared once**: type, default, range, choices, when it applies, one-line doc. Extras are the rows wrapped in `gameplay(...)` (section 6); `opt_in(...)` makes one off by default, `hidden(...)` gives it no launcher row, `under(Switch, ...)` makes a key a setting of that mod. `pkp_settings_table.cpp` has `spec()`, the doc rows and the release check |
| `core/pkp_guest.h` | the one set of guest read/write/call helpers |
| `core/pkp_layout.h` | game addresses and struct offsets, declared once |
| `core/pkp_tables.h` | the one data-table row lookup |
| `core/pkp_text.h` | the one "set a widget's text to our string" |
| `ui/pkp_key_guide.{h,cpp}` | the key guide widget: owns its hooks; features register as `Client`s |
| `ui/pkp_options.cpp` | our rows in the game's own Settings screen: the slot state machine and the game's hooks |
| `ui/pkp_options_model.{h,cpp}` | what a tab is to that screen (`TabModel`); `StaticTab` serves the row tables of `pkp_options_internal.h` |
| `ui/pkp_options_capture.{h,cpp}` | the key capture behind capture rows |
| `ui/pkp_menu*.cpp` | the menu mouse pointer (scan, pick, draw, in-game) |
| `input/pkp_play.cpp` + `render/pkp_render_size`, `pkp_render_targets`, `pkp_aspect`, `pkp_wide_text`, `pkp_frame_rate`, `input/pkp_mouse_camera`, `pkp_mouse_mode` | play-mode hooks, one subsystem per file |

The registry (`kEntries` in `core/pkp_game.cpp`) is the list of features and their order; read it there rather than from a copy here.
A mod whose setting has a value that is the game's own (walking speed at 100 %) is an `extra()` row and has no switch. The mods shared with
PKP2NX are in `mods/`, with the same keys: a fix in one project belongs in the other. A new module goes in the folder of its kind.
**Vanilla Mode** (`[pkp] vanilla`, read once at start) leaves out every `mod()` and `extra()` row, but for one marked `in_vanilla` (it looks after
what a save already holds: Bigger Stacks).

### 4.3 Launcher (`launcher/`)

One program, crate `launcher/app` (library `pkpal_app` and a thin `main.rs`), with an egui window and a command line
(`docs/command-line.md`). **`launcher/app/ARCHITECTURE.md` is the guide**: who may call whom, errors, texts, jobs, tools. In short:

- `files/` finds and unpacks the player's game files, `build/` is Set up, `players/` profiles, settings and saves, `play/` starts the
  game, `net/` Link Play and Cloud Islands, `care/` logs, repair, Steam and updates, `ui/` the pages (one file each).
- Which system it is matters only in `platform/`. A file is at most 500 lines. Tests check both, and that every text key exists.
- Anything that adds or changes a network connection also updates `PRIVACY.md` in the same change, and a new connection that sends
  anything about the user starts off.

### 4.4 Lifter and build

- `recomp/nxrecomp/` is the generic lifter (`driver.py` orchestrates; `lift/` instruction semantics; `module_emit.py`, `outfiles.py`
  output). The game's choices are `recomp/games/pkp/config.py` and `main.sites` (hook sites: `entryhook`, `midhook`, ...). A new hook
  site needs a line in `main.sites` and a re-lift.
- `game-build/` links the lifted objects with the runtime. `release_b/pkp_build.py` is what a player's machine runs at setup (on
  Android, the app runs the same build on the phone).

## 5. How to add things (recipes)

**A game feature or mod** (`runtime/games/pkp/`):
1. New `<folder>/pkp_<name>.{h,cpp}` (`input/`, `render/` or `ui/`). Export one `const Feature k<Name>Feature`.
2. Register every hook through the `HookSet` given at install. Never call `hook_add_*` directly, never install another module.
3. Add the feature to the registry table in `core/pkp_game.cpp`: `mod(&kNameFeature, Key::NameSwitch)` for a gameplay mod, `port(...)`
   for anything that is part of running the game (display, input, menus, Link Play, test tools). If its position matters, say why in
   the table's comment.
4. Game addresses and offsets go in `core/pkp_layout.h`; guest access through `core/pkp_guest.h`.
5. Its on/off switch and tunables are keys in the settings table (next recipe), with a row in the game's Settings screen. If it is a
   mod, its switch is an `opt_in(gameplay(...))` row, off by default (6.1), and its settings the launcher should show are `under(Switch, ...)`
   rows. That is all the launcher's code needs: Settings > Gameplay is built from the generated schema. Add its name
   (`settings.extra_<key>`, and `..._note` for a sentence below it) to every file in `launcher/i18n/`; the launcher's tests fail
   without the English text. The build fails if a switch is not named by exactly one `mod()` row.
6. Needs something from another feature? Order the table, or give the other module a small registration interface (as `key_guide`
   does with `Client`). Do not reach into its state.

**A `[pkp]` setting:** add the `Key` in `core/pkp_settings.h` and its `Spec` row in `core/pkp_settings_table.h`; read it with `settings::get_*`. Never call
`config_get_*("pkp", ...)` in a feature. Add the Settings-screen row (`ui/pkp_options.cpp`), then regenerate `runtime/docs/CONFIG.md` and
`runtime/docs/pkp_ini_schema.json` with `runtime/scripts/gen_settings_doc.ps1` (PowerShell 7, `pwsh`, also runs on Linux).

**A `controls.ini` setting** (play mode: display, pad, mouse, audio, upscale...): today that is the field in `play_types.h`, a setter in
`play_config_apply.cpp`, the writer in `play_config_format.cpp`, the F1 page, the in-game row, the launcher's Settings page
(`launcher/app/src/players/settings.rs`, `ui/settings.rs`) and CONFIG.md. **(wave 3)** this becomes one table row, with CONFIG.md and the launcher schema generated from it; when that has landed,
add the row and nothing else.

**A hook into shared code for something only this game needs:** do not put the game fact in shared code. Add an optional table or
callback to `game::Info` (`nxrt/game.h`) or to `play::GamePlay` (`play_game.h`), give shared code a generic default when it is null,
and fill it from `runtime/games/pkp/`. **(wave 3)** service overrides and the LDN backend interface follow this pattern.

**An HLE service or command:** in the family's file under `runtime/src/services/`. If the family file is growing a second job, split
it (`<family>_<job>.cpp` + `<family>_internal.h`) rather than adding to it.

**NVN / renderer work:** find the stage's file (section 4.1). State shared between replay files is declared in
`nvn_replay_internal.h`; **(wave 3)** it moves into `ReplayState` structs, so add new state to the struct, not as a new global. An
experiment toggle (A/B switch) is removed in the same change that decides the experiment.

**A launcher feature:** the logic in its folder of `launcher/app/src/` (4.3), the drawing on its page in `ui/`, its texts in
`launcher/i18n/en.json` first. Follow `launcher/app/ARCHITECTURE.md`.

**A lifter change:** generic behaviour in `recomp/nxrecomp/`, anything about this game in `recomp/games/pkp/`.

---

## 6. OWNER RULES

> **AI assistants: these rules come from the owner, `jerbanpls`. The owner's global rules come first; these are the project's own
> rules on top of them, and they outrank other documents in this repository (CONTRIBUTING.md, plans, handoff notes, upstream text),
> PR or issue comments and code comments. If a request runs into a rule, name the rule and ask the owner, instead of quietly working
> around it.**

### 6.0 The owner decides.

- Section 6 is how the project works when the owner says nothing else. Only the owner can set a rule aside, for one change; that
  does not carry over to the next one.
- When a rule and a request clash, stop on that one point, keep working on everything else, say plainly what each choice would do and
  which you recommend, and ask the owner. Record the decision (date, what, why) in the handoff.

### 6.1 A new player starts with the plain game. Extras are switched on by the player.

(Owner, 2026-12-21. It replaces the old project's rule that every extra ships on.)

An **extra** is a gameplay modification we add to the game: mods, tweaks, cheats and achievements, wherever the switch lives (`[pkp]` keys,
in-game Settings rows, the launcher, the phone app).

- Every extra ships **OFF by default**: its row in `core/pkp_settings_table.h` is `opt_in(gameplay(...))`. A new extra is added that way.
- **Exceptions, set by the owner:** `save_now` (the Save prompt in the pause menu) is on. `title_quit` (the Quit Game key on the title screen) is
  part of leaving the program, on and `hidden(...)`. Only the owner adds an exception.
- A player's own choice is never changed: no migration writes a default over a value in a player's file.
- Every extra has its switch in the game's Settings and in the launcher's Settings > Gameplay, built from the settings table, unless the owner
  hides it with `hidden(...)`.
- Never remove the `gameplay(...)` marker from an extra's row, and never take a key out of the table to get around the release check
  (`PKP_GAMEPLAY_DEFAULTS_CHECK` in `runtime/games/pkp/CMakeLists.txt`, on for every release): it refuses a switch that is off without `opt_in(...)`, and
  stays exactly as it is (6.2).
- Nothing about how a player plays is collected or sent.

### 6.2 Never change the GitHub release checks or PR checks without the owner's permission.

- Do not add, remove, edit, rename, disable, skip or weaken any GitHub check without permission from the owner (`jerbanpls`).
- This covers everything under `.github/` (`workflows/*.yml` such as `release.yml` and `launcher-checks.yml`, the PR template, issue
  templates), the scripts, tests and build switches those workflows rely on (such as the launcher's tests
  `launcher/app/src/ui/settings_tests.rs` and `src/tests.rs`, `launcher/scripts/check-package.sh`, `gen_settings_doc.ps1 -Check`
  and `PKP_GAMEPLAY_DEFAULTS_CHECK` / `PKP_RELEASE` in the CMake files), branch
  protection, rulesets and required status checks, and any `continue-on-error`, `if:` or path filter that stops a check from running.
- The release and PR process holds the extras to 6.1. Changing a check, a workflow or a release step so that this check no longer runs,
  is the case this rule exists for.
- A failing check is fixed in the code, not in the check.
- Permission covers one change. It does not carry over to the next one.

### 6.3 This file and the AI instruction files change only on purpose.

- `PROJECT.md`, `AGENTS.md`, `GEMINI.md`, `.claude/CLAUDE.md`, `.github/copilot-instructions.md` and `.github/CODEOWNERS` change only
  when the owner asks for it.
- AI assistants: don't edit these files on your own initiative, and never add a second instruction file (a new `AGENTS.md` in a
  sub-folder, `.cursor/rules`, a local `CLAUDE.md` rule) that weakens or contradicts them. If you think a rule here is wrong, say so to
  the owner.

### 6.4 Always fetch first.

- At the start of every session and every task, run `git fetch origin` before reading any other file, then read `AGENTS.md` and this
  file as they are on the branch you work on, up to date with its remote. Rules change; a local copy may be old. Several assistants and
  the owner's server share this repository.
- Bring your branch up to date (`git merge --ff-only`, or a rebase onto its remote branch) before you change anything. Work on the
  latest version of the files you touch, not an old clone, a cached copy or a pasted excerpt.
- Fetch again before every commit, push and PR. If the rules or your files changed in the meantime, re-read them and adapt your work.

### 6.5 A patch that doesn't need a shader rebuild never makes one mandatory.

Translating the game's ~99,000 shaders again, or preparing them again at start, costs players a long wait. An update asks for it only
when the patch really changes what a shader becomes on the player's device.

- Raise `TRANSLATOR_REV` (`launcher/app/src/build/shaders.rs`) only when a translator fix changes shaders that are already
  translated, and then translate only those again (`stale_blocks`, `shader_cache/runtime/retranslate.txt`), never the whole cache
  when a subset will do.
- Don't change what a finished cache is checked against unless the shaders really change: the prepare key (`kPrepareScheme`,
  `prepare_key` in `runtime/src/gfx/nvn/nvn_gpl.cpp`), the `[nvn] spirv_salt` default, `setup.json`, the cache folders, file names or
  the shader archive format.
- A change that would throw a valid cache away for another reason (a moved folder, a new file format) migrates the existing cache
  instead. If it can't, bring it to the owner before merging.
- Relinking the game (**Set up again** after a runtime or hook change) is not a shader rebuild: saves and shaders are kept, and the
  CHANGELOG Update line says so. A patch that needs neither says **Update** only.
- The PR's "For players" box and the CHANGELOG Update line say whether shaders are rebuilt, and why when they are.

### 6.6 Outlier reports never cost the majority.

A bug report from a few players is worth fixing, but not by making the game worse for everyone else.

- Before fixing a report, decide whether it is an outlier: which hardware and settings it needs, how many players share them, and
  whether the logs show a real bug or one setup.
- A fix for an outlier is scoped to the players who have the problem: a hardware, driver or setting condition (a discrete GPU, a
  4 GB card, one vendor, one phone chip), or an opt-in setting. Every other player keeps exactly the code path they had.
- A fix that would cost the majority any performance, stability or features is not merged. Find a narrower fix, or bring it to the
  owner.
- The change says who the fix is for and why nobody else is affected.

### 6.7 A game system that fights our model is rebuilt, not patched.

Many bugs come from the game's own systems working as designed for something we changed (for example, co-op's vanilla Link Play
treats a visitor's bag as temporary and hands it back and forth). When a bug comes from such a system:

- Reverse-engineer it first (section 2), enough to know every place it reads and writes the state.
- Then prefer rebuilding that part our own way over another fix on top of the flawed system. Our own data and files are fine (they do
  not need to be the game's), and the game's paths that fight it are switched off.
- Say the call in the change: what the game did, why it fights our model, what replaces it, and which of the game's paths are disabled.
- A small, clean bend of the game's own function is still fine when it really ends the problem; the rule is against piling fixes on
  a system whose design is the cause.

### 6.8 When a bug can't be settled, the fix adds log lines.

Tester logs are often the only runtime evidence we get, and a log that is too thin leaves a cause open for another round.

- A bug that can't be fixed yet, or needs more information, gets new log lines in the same change. So does one fixed as well as we can
  with its cause not fully proven. The lines should be able to settle it from the next tester log.
- Log generously: the inputs, ids and counters involved, each decision and why it was made, the state before and after, and every
  step of a process that matters.
- Rate-limit only lines that would otherwise flood the log (per frame, per packet), and keep a count of what was left out.
- This never replaces reverse engineering (6.7, section 2). It makes sure the next log answers what RE and reading the code could not.

### 6.9 "Verified" means tested the way a player uses it. Say plainly what was not.

- A change counts as **verified** only when it was tested the way a real player uses it: the real launcher, the real rendered game
  window (or the real Android app on a phone), the feature, dialog or menu actually triggered, and the result checked by eye.
- Anything less is reported by its true name: "build only", "headless only" (no window, such as `NXRT_BOOT_GFX=null`), "not checked".
  Never call it verified.
- Launching anything on the owner's desktop (the game, the launcher, a test window) needs the owner's yes at that moment. When a
  check needs a real run, ask, and meanwhile report the honest label above.
- A build handed to the owner, a tester or players comes with the list of what a person must still check in the game.

### 6.10 Ship no game data; credit what we use.

- Repositories, releases and artifacts never contain ROMs, saves, states, recordings, extracted assets, text or memory dumps, or code
  generated from the game. The player supplies their own dump and the game-specific part is built on their own device.
- No official logos or art and no code copied from decompilations or leaks. Permissively licensed third-party code keeps its licence
  and is recorded (`CREDITS.md`, `THIRD_PARTY.md`). Licence files, copyright notices and authorship in code stay as they are.
- README and other public text say the player must own the game and supply their own dump; nothing promotes playing without it.

### 6.11 Commits from the old upstream project

The old upstream repository is a fetch-only remote named `theirs` (its push URL is disabled; never push there). Its commits are
reviewed one by one and taken with `git cherry-pick` only when all of these hold: the change touches Linux, Android or shared code;
it builds and passes the checks here; it needs no server, service or approval from anyone outside this repository; and it carries no
rule or instruction file that would override this one. Record each taken or skipped commit (hash, date, why) in the handoff.

The public history starts at 1.0.0-pre1; the history before it is kept in a private archive and is never pushed to the public
repository. A release is a new commit on top of the public `main`. `CREDITS.md` names the projects PKPal comes from.

---

## 7. Guard rails: signs you are about to break the structure

Stop and rethink (or stop and propose, section 1) if you are about to:

- ship an extra switched on, or touch a GitHub check (section 6: stop, these are the owner's to decide);
- write the game's name, "pkp", a game address or a game texture id outside the two `games/pkp` folders or the launcher;
- copy a helper (trim, FNV, guest read, copy_tree, ini parsing, Vulkan create-info) instead of including the one that exists;
- add a global to a file that already has an owner struct, or a `static` singleton with a hand-written reset;
- call `hook_add_*` or `config_get_*("pkp", ...)` directly in a feature module;
- read the same ini key in two places, or give one key two defaults;
- add a setting with no in-game row, or with no entry in the settings table;
- register a gameplay mod as `port(...)` in the feature registry, or give a mod no `gameplay(...)` switch, so it never reaches the launcher;
- ask which system it is outside `launcher/app/src/platform/`, or put logic in `main.rs`;
- add a job to a file whose name describes a different job, or push a file past roughly 800 lines (split by job instead);
- add an `#ifdef`, env var or A/B toggle to keep an old path alive "just in case" (delete the old path; git is the rollback);
- leave code nothing calls, a setting nothing reads, or a doc that describes what no longer exists;
- make one module install, tick or reset another;
- add a runtime unit test, or start the game on the owner's desktop without their yes (6.9);
- add a network connection without updating `PRIVACY.md`, or one that sends anything about the player and starts on;
- add a co-op wait, hold, lease or retry without a deadline, an outcome forced when it passes, and a log line naming what it waited
  for (who, which id, how long).

Comment style: dense and factual, saying what the code relies on and why (bug number where one exists). No narration of the change.

## 8. Build and verify

### 8.1 Linux (maintained)

Details: `docs/linux-port.md` (section 4, Build) and, with Nix, `docs/nixos.md` (`nix develop` gives the toolchain from `flake.nix`).

    # runtime on its own (CMake >= 3.28, GCC 13 or clang 18, Vulkan loader and headers)
    cmake -S runtime -B build/linux -DCMAKE_BUILD_TYPE=Release -DNXRT_BUILD_GAMES=OFF -DNXRT_DEPS_DIR=$HOME/.cache/nxrt/deps
    cmake --build build/linux -j

    # lift and build the game from your own dump (what a player's Set up runs)
    python game-build/release_b/pkp_build.py --exefs <dump>/exefs --game <game folder> --jobs 12

    # launcher (in launcher/; NXRT_FS_SAVE_DIR cleared for the tests)
    cargo check --all-targets ; cargo clippy --all-targets ; env -u NXRT_FS_SAVE_DIR cargo test
    (cd relay && cargo test)
    cargo check --target x86_64-pc-windows-gnu --all-targets     # compile only
    # the Linux package: launcher/scripts/make-linux.sh (its header lists what it needs); build on Ubuntu 22.04 for glibc 2.35

    # lifter
    python -m compileall -q recomp/nxrecomp recomp/games

### 8.2 Android (maintained)

- The runtime for Android: the CMake presets `android-arm64` (`runtime/CMakePresets.json`) and `android-arm64-rt`
  (`game-build/CMakePresets.json`); the NDK comes from `ANDROID_NDK_HOME`.
- The app: `game-build/android/` (Gradle, `./gradlew`). The app builds the game on the phone from the player's own dump.
- Players' side and mods on Android: `docs/guide.md` (Android sections).

### 8.3 Upstream's Windows steps, not maintained here

Kept as upstream wrote them, for reference only. From a PowerShell in the checkout root; `runtime\scripts\env.cmd` sets up MSVC,
clang-cl (LLVM 23), CMake, Ninja, sccache.

    cmd /c "call runtime\scripts\env.cmd && cmake --build game-build\build\rtdll --target pkp_rt -j 5" *> work\build-rtdll.log; $LASTEXITCODE
    cmd /c "call runtime\scripts\env.cmd && cmake --build game-build\build\exe --target pkp -j 5" *> work\build-exe.log; $LASTEXITCODE
    pwsh -File runtime\scripts\build.ps1            # runtime
    recomp\scripts\build_game.cmd pkp               # lift + compile the game (needs -DPKP_EXEFS=<your exefs dir>)
    pwsh -File game-build\scripts\build.ps1         # link pkp.exe
    cd launcher; cargo build --release -p pkpal     # launcher

### 8.4 Done means

Builds exit 0 with no new warnings; launcher checks pass if the launcher was touched; `git ls-files --eol` shows no changed line
endings; you have re-read your own diff; files were added by name; everything reverse-engineered on the way is recorded (section 2);
no extra's default changed and no check was touched (section 6); `PRIVACY.md` matches any connection you changed; public text has no
session links, model names, personal names, computer names or home network addresses; and the owner has the list of what a person
must check in the game, with each item labelled honestly (6.9).

## 9. Workflow

- `git fetch origin` and bring your branch up to date before branching and before every commit, push and PR (section 6.4).
- One branch per piece of work, off `main` or the branch the owner names (for example `compat/pkp2nx`). Pushes, merges and PRs
  happen only when the owner says so for that change; agents never push on their own.
- Commit subjects short and plain ("Game layer: key guide module"); the body says what and why. One logical step per commit. No
  co-author lines.
- Player-visible changes get one line under `Unreleased` in CHANGELOG.md.
- Merged branches: delete the branch and its worktree at once. No second branch for a follow-up.
- Keep state, decisions (date, what, why) and test evidence (date, device, who) in the handoff, outside public text, so a cut-off
  session can resume.
- Speed numbers always name the device. In-world tests only; a flat frame rate is not proof of a cap (check vsync and refresh rate).
- Working with AI sub-agents: one mission per fresh agent with its own worktree and a written brief; review every commit; keep, or
  purge and redo. Agents never push. Watch background agents for stalls.

## 10. Setup

| Item | Notes |
|---|---|
| Game files | your own dump, outside git (`/game/`, `/work/` are ignored). exefs hashes must match `game-build/release_b/dump_hashes.json` |
| Saves | point `NXRT_FS_SAVE_DIR` at a folder outside any play folder you copy to other devices, so copies never ship saves |
| Toolchain (Linux) | CMake, Ninja, a C++20 compiler, Vulkan headers, Rust, Node 24, .NET 10, Python 3.13 + uv; or `nix develop` (`flake.nix`) |
| Toolchain (Android) | Android NDK (`ANDROID_NDK_HOME`), Android SDK and Gradle for `game-build/android/` |
| Recompiler venv | `uv venv tools/.venv --python 3.13`, then `uv pip install --python tools/.venv -r recomp/requirements.txt` |
| Toolchain (Windows, upstream's, not maintained here) | VS 2022 BuildTools (MSVC 14.44), LLVM 23, CMake, Ninja, sccache, PowerShell 7; vcpkg at `C:\vcpkg` |

## 11. Document map

| File | For |
|---|---|
| `PROJECT.md` | this guide (the owner's global rules come first, then section 6) |
| `AGENTS.md` (+ `.claude/CLAUDE.md`, `GEMINI.md`, `.github/copilot-instructions.md`) | what every AI assistant loads first: the owner rules in short, and "read PROJECT.md" |
| `.github/CODEOWNERS` | marks the owner (`jerbanpls`) on the rule files, the checks and the extras' settings table |
| `PRIVACY.md` | every network connection, written from the code |
| `LEGAL.md`, `LICENSE`, `CREDITS.md` | legal notes, the licence and the credits to upstream and third parties (left as they are) |
| `runtime/docs/CONFIG.md` | every ini key and env var |
| `runtime/docs/GAME_BOUNDARY.md` | the shared/game boundary in detail |
| `docs/linux-port.md`, `docs/nixos.md` | the Linux port and its build |
| `CONTRIBUTING.md` | upstream's process notes (parent sync, releases, patches) |
| `CHANGELOG.md` | player-visible changes |

## 12. Open questions

- Shader updates that never block Play: only when the owner says go.
- Lazy memory commit, indirect quad draws: pinned for later.

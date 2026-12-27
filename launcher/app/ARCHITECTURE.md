# PKPal's launcher: how it is built

For people who change the launcher. What the program does for a player is in `docs/guide.md`, its command line in `docs/command-line.md`,
its connections in `PRIVACY.md`. The signatures below are only named; the comment above each function is its contract.

## One picture

    main.rs -> lib.rs (run) -> cli.rs      --set-up, --play, --host, --help, --version
                            -> ui/         the window
    cli and ui  ->  build  files  players  play  net  care          what the launcher can do
    all of them ->  config  paths  ini  fsutil  log  jobs  i18n  error  timefmt      the base
                ->  platform/                                      the only place that knows which system it is

- An arrow goes one way. The middle row never calls `ui/` or `cli.rs`, and the base never calls the middle row. A module of the middle
  row tells how far it is through its `Job` and how it ended through its `Result`.
- The crate is a library (`pkpal_app`) with a thin `main.rs`, so that `examples/picture.rs` draws the very same window.

## Who does what

| Folder or file | Job | May call, besides the base |
|---|---|---|
| `files/` | find the player's game files, look at them, unpack them (`scan`, `unpack`, `writecheck`) | |
| `build/` | checks before Set up, Set up itself, the shader cache, the tools of the package | `files`, `players::settings` |
| `players/` | profiles, the game's settings, copies of saves, import and export | |
| `play/` | start the game, wait for it, what follows after it | `players`, `build` |
| `net/` | Link Play, this PC's addresses, the relay, a Cloud Islands server | `players::settings`, the crate `launcher/relay` |
| `care/` | logs for a report, repair, Steam, menu entry, the icon, updates | `players` |
| `ui/` | draw, and call the others | all of the above |

`ui/app.rs` is the frame: tabs, the job's card, messages, the pad's hints, focus, the end of jobs and of the game. Each page is one file
with one `ui::Page`. `ui::Cx` is all that pages share.

## Rules

A test checks those marked (T), most of them in `src/tests.rs`.

**Systems.** `cfg(windows)`, `target_os` and `std::os` appear in `platform/` only (T). `linux.rs`, `macos.rs` and `windows.rs` have the same
functions with the same signatures; what Linux and macOS share is in `unix.rs`.

**Files.** One job per file, 500 lines at most (T).

**Errors.** `crate::Error` is a key of `en.json`, its arguments and an English detail. `text()` is for the player, `log_line()` for the log.
`.or_error("key")?` turns any failure into one, also `Result<_, String>` of carried code. The text says what the player can do; the
system's own words go into the detail. `Error::stopped()` means Pause or Cancel and is no fault.

**Texts.** `t("key")`, `tf("key", &[("name", &value)])`. A key starts with its folder or page. New text goes into `i18n/en.json` first,
one key a line; every key in the sources must be there (T). A missing translation shows English;
`cargo test -- --ignored translations` lists what is missing. A new character may need the font made larger: a test says which.

**Long work** is a `Job`. `phase(text, 0.1..0.4)` at each step, `progress` as often as wanted, `log` for lines of tools, `check()?` at least
once a second. Pause keeps what is finished, and a later start goes on from there; Cancel takes back what was begun. Carried code that wants
an `AtomicBool` gets `stop_flag()`. The window runs one job at a time: `cx.start_job("title.key", work)`. Short reading in the background is
a `jobs::Loader`. No page reads a disk while it draws.

**Tools** (Python, the compilers, the shader translator) start through `platform::Tool::spawn(command, priority)` and end with the launcher.
On Linux, start a tool and wait for it on the same thread. The game never starts this way: a player may close the launcher and go on playing.

**The launcher's settings** are `launcher.json` under PKPal's id. Everybody saves through `config::update`, pages by `cx.change(..)`: it
changes the file as it is now, so that a job and the window never undo each other. The file of an earlier test build is read only after the
player said yes (`config::earlier_file`, `load_earlier`); an empty `game_dir` in it means "ask for the folder".

**The game's settings** (`pkp.ini`, `controls.ini` and a player's own files over them): `players/settings.rs` alone knows which file a key is
in. `net/` and the pages go through it. `play/start.rs` always writes `[fs] save_dir`.

**Saves.** Whatever replaces a save copies it first (`players::backup`) and refuses while the game runs. A failure leaves the old save as it
was. The formats on disk are those of the earlier test builds; fields a file has and we do not know are kept.

**Shaders.** A valid cache is never thrown away. Folders, marker and archive format stay as they are (PROJECT.md 6.5). Set up in the window
ends once the shaders of `assets/first_shaders.txt` are there (`Stage::Playable`); `ui/rest.rs` starts the job for the others by itself.
It is the one job that gives way: `cx.start_job` pauses it for any other, so `cx.busy()` is false while it runs. `--set-up` does all.

**Connections.** Nothing goes online by itself: the update check and Cloud Islands start off (T). A new connection changes `PRIVACY.md` in the
same change.

**Controls.** Pages take them from `ui/widgets.rs`, or pass their own through `widgets::focusable`; otherwise a pad cannot reach them. Sizes
follow what was used last, `Input::Mouse` or `Input::Pad`; Steam's Game Mode is always `Pad`. Escape and B are one step back: first
`Page::back`, then the page before.

## Carried from Recompia

The code that guards saves, profiles, copies and packed shaders is taken over with its authors' notice at the top of the file, and
`CREDITS.md` names it. Screens and flow are PKPal's own.

## The garden

`ui/look.rs` has the colours and sizes, `ui/garden.rs` the pictures around the pages (`assets/garden`, drawn by
`tools/art/draw_backgrounds.py launcher`). They stand still, and an idle window draws nothing (T). Text stands on a card or on the plain
ground, never on a picture; its contrast, that of the controls' edges and of the focus ring are tested (T).

## Fonts

`assets/fonts`: Fredoka SemiBold for the name PKPal and, in languages without accents, for titles; a part of Noto Sans CJK SC for Chinese,
Japanese and Korean. Both are under the SIL Open Font License 1.1; the licence texts lie beside them. One CJK font serves four languages,
so Japanese shows a few characters in their Chinese form.

## Commands

From `launcher/`. The variable is cleared because it may name a folder with real saves.

    env -u NXRT_FS_SAVE_DIR cargo test
    cargo clippy --all-targets
    cargo check --target x86_64-pc-windows-gnu --all-targets
    scripts/picture.sh out.png 1280x800 light ja next next      # the window on a screen nobody sees

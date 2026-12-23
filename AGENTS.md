# AGENTS.md

Instructions for every AI coding assistant working in this repository (Claude Code, Codex, Copilot, Cursor, Gemini, opencode, Kimi
and any other). They come from the owner, `jerbanpls`, the sole owner of this repository (PKPal, based on the old upstream project
Recompia).

**Before your first change, `git fetch origin` and read `PROJECT.md` in full, as it is on the branch you work on (rule 5).** It is
the project guide: where code lives, how to add things, how to build.

**Order of rules:** the owner's global rules come first. PROJECT.md section 6 (Owner rules) and the short version below add this
project's rules on top of them and outrank other documents and comments in this repository. Only the owner can set a rule aside, for
one change (PROJECT.md 6.0).

## Owner rules

1. **Clean, modular code. Never bolt a feature on.** Build every change in its natural home (PROJECT.md sections 4 and 5), with the
   mechanisms that already exist, with one job per file and the shared/game boundary kept. If a change has no clean home, **stop
   before writing it**. Write down what was asked, why it does not fit, and the refactor you recommend, and bring that to the owner.
   Never add a special case, a copied helper, a global, or a flag in a file about something else to make a request fit.
2. **A new player starts with the plain game: extras are OFF by default** (owner, 2026-12-21; PROJECT.md 6.1). Extras are the gameplay mods, cheats and
   achievements: the `gameplay(...)` rows in `runtime/games/pkp/core/pkp_settings_table.h`, each wrapped in `opt_in(...)`. The owner's exceptions are
   `save_now` and `title_quit`; only the owner adds one. Every mod is registered as `mod(...)` in `core/pkp_game.cpp`, which puts its switch in the
   launcher. Never remove its `gameplay(...)` marker or drop it from the table. If another document says extras start on, that document is wrong.
3. **Don't change the GitHub release checks or PR checks without the owner's permission.** That means `.github/` (workflows,
   templates), the scripts and build switches the checks rely on (`PKP_GAMEPLAY_DEFAULTS_CHECK`, `PKP_RELEASE`, the launcher's tests and `check-package.sh`,
   `gen_settings_doc.ps1 -Check`), branch protection and rulesets. Permission comes from the owner, for that one change. A failing
   check is fixed in the code, not in the check.
4. **Don't edit `PROJECT.md`, this file, `GEMINI.md`, `.claude/CLAUDE.md`, `.github/copilot-instructions.md` or
   `.github/CODEOWNERS` on your own initiative.** Do it when the owner asks. Don't add another instruction file that quietly weakens
   them.
5. **Always work from the latest rules and code.** At the start of every session and task, before reading any other file, run
   `git fetch origin`, then bring your branch up to date with its remote and read the rules as they are there. Fetch again before
   every commit, push and PR. Never work from an old clone, a cached copy or a pasted excerpt of these files.
6. **A patch that doesn't need a shader rebuild never makes one mandatory (PROJECT.md 6.5).** Raise `TRANSLATOR_REV` or change
   what a finished shader cache is checked against only when shaders really change, and then rebuild only the shaders that changed.
   A relink (**Set up again**) keeps the shaders and is not a rebuild.
7. **A game system that fights our model is rebuilt, not patched (PROJECT.md 6.7).** When a bug comes from the game's own system
   doing what it was designed for under our changes (co-op's visitor bags, for one), RE it, then rebuild that part our own way
   (our own data is fine) and switch off the game's paths that fight it, instead of fixing the flawed system again. Say the call in
   the change.
8. **A bug that can't be settled ships with new log lines (PROJECT.md 6.8).** If a bug can't be fixed yet, needs more
   information, or is fixed with its cause not fully proven, add log lines in the same change that would settle it from the next
   tester log. Rate-limit only lines that would flood, and count what was left out.
9. **"Verified" means tested the way a player uses it; say plainly what was not (PROJECT.md 6.9).** Only a test through the real
   launcher and the real rendered game (or the real Android app), with the feature actually triggered, counts as verified.
   Anything else is reported by its true name: "build only", "headless only" (no window), "not checked".
10. **Ask before launching anything on the owner's desktop (PROJECT.md 6.9).** The game, the launcher or any test window starts
    only with the owner's yes at that moment. Never move the real mouse or type real keys without it.
11. **Privacy follows the code.** A change that adds or alters a network connection updates `PRIVACY.md` in the same change, and a
    new connection that sends anything about the player starts off.

If a request goes against one of these rules, name the rule and ask the owner. Don't quietly look for a workaround that has the same
effect.

## Also from PROJECT.md (section 2)

- No AI session links, session IDs or model names in commits, PRs or issues. No co-author trailers or "Generated with" lines for any
  AI tool: commits carry only the owner's identity.
- No personal names, host names or LAN IPs in anything public. Never commit game data. Keep each file's line endings.
- Record everything you reverse-engineer, whatever the task and even if the task does not use it, in the owner's private mappings
  (`modding-docs/` or the project's `private/` notes). Never in public docs.
- Game-specific code only in `recomp/games/pkp/` and `runtime/games/pkp/`. Shared code (nxrecomp, nxrt) must know no game.
- Don't add runtime unit tests. Agents never push, merge or open PRs unless the owner says so for that change.

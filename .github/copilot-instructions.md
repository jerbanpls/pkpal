# Copilot instructions

Follow `AGENTS.md` and `PROJECT.md` in the repository root. The owner, `jerbanpls`, is the sole owner; the owner's global rules come
first and PROJECT.md section 6 (Owner rules) adds this project's rules. When reviewing a pull request, flag any of these as a blocking
problem:

- A feature bolted on instead of built in its natural home (PROJECT.md sections 1, 4, 5 and 7): special cases, copied helpers, new
  globals, game facts in shared code, a file taking a second job.
- An extra (a `gameplay(...)` row in `runtime/games/pkp/core/pkp_settings_table.h`) that starts on, loses its `gameplay(...)` marker, or
  leaves the table. A new player starts with the plain game: extras are OFF by default, wrapped in `opt_in(...)` (PROJECT.md 6.1). The
  owner's exceptions are `save_now` and `title_quit`; only the owner adds one.
- Any change to `.github/`, release or PR checks, `PKP_GAMEPLAY_DEFAULTS_CHECK` / `PKP_RELEASE`, or the check scripts, unless the PR
  says the owner asked for it (PROJECT.md 6.2).
- Any change to `PROJECT.md`, `AGENTS.md`, `GEMINI.md`, `.claude/CLAUDE.md`, this file or `.github/CODEOWNERS`, unless the PR says the
  owner asked for it (PROJECT.md 6.3).
- A new or changed network connection without a matching `PRIVACY.md` update, or co-author trailers / "Generated with" lines.

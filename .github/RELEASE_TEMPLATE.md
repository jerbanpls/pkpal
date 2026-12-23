# Release notes template

The release workflow (`release.yml`, started by hand) takes a version's `CHANGELOG.md` section (`## PKPal x.y.z`, or `## PKPal x.y.z-preN` for a
test version) as the notes of a **draft** release. The owner publishes it. To prepare one: rename `## Unreleased` to the version heading, write it
in the shape below, and set the same version in `launcher/app/Cargo.toml`.

## Rules

- **Lists, not paragraphs.** One change = one bullet, one line. Need more? One level of sub-bullets, no deeper.
- **Lead with what the player sees,** then the issue number: `- Fixed the dashed outline around tiles missing (#242)`.
- **Start each bullet with a verb:** Added, Fixed, Changed, Removed.
- **Numbers as before and after,** and name the device: `- Setup free space needed: 31 GB, now 14 GB`.
- **Group by area,** most played first. Leave out areas with no changes. Areas: Link Play, Gameplay, Graphics, Performance, Controls, Launcher,
  Android, Linux, Windows, macOS.
- **Highlights** = 2 to 4 bullets, the biggest first.
- **No HTML** (comments, `<details>`): the launcher and the phone show it as text.
- Developer detail (paths, functions) goes only under **For developers** at the end.

## Copy this

```markdown
## PKPal x.y.z

**You must own the game and supply your own dump of it, game update 3.0.0.** PKPal contains no game files.

**Update:** press **Update**. No **Set up again** needed.

### Highlights
- <Biggest change, in player words>
- <Second biggest>

### Known issues
- <What is still broken>: <workaround, if any>

### Link Play
- Added <thing players can now do> (#123)

### Graphics
- Fixed <what looked wrong> (#123)

### For developers
- `<path>` `<function>`: <what changed and why>
```

The **Update** line takes one of:

- `press **Update**. No **Set up again** needed.`
- `press **Update**, then **Set up again** once (<why>, about <N> minutes on <device>). Saves and shaders are kept.`

# Changelog

Changes before PKPal 1.0.0, Recompia's own releases among them, are in [docs/recompia-changelog.md](https://github.com/jerbanpls/pkpal/blob/main/docs/recompia-changelog.md).

## PKPal 1.0.0-pre2

This update fixes the problems found in the first test build. **If you play on Windows, you need this version.**

**You must own the game and use your own copy of it, game update 3.0.0.** PKPal contains no game files.

**Update:** Press **Update** in PKPal. Your saves, your settings and the finished shaders are kept. If the game used to freeze on your first visit to a town, press **Set up again** once. On Android: install the update and open PKPal. It tells you if there is one more step.

### Windows
- Fixed: Set up stopped right away with the message "Parts of the package are missing".
- Fixed: The game could not find its files if you chose your own game folder.
- Fixed: After some updates, PKPal kept using the old version of the game.
- Fixed: The picture could freeze for more than a second when many new things appeared at once.
- Improved: On PCs with a smaller processor, houses and ground appear sooner when you visit a town for the first time.
- Improved: On PCs with a smaller processor, your other programs keep responding while you play.

### Android
- Fixed: Phones with 8 GB of memory now use the low-memory settings, as intended.

### Windows, Linux and Mac
- Fixed: On PCs with a basic graphics chip, the game could freeze for up to 10 seconds on your first visit to a town.
- Fixed: Updates did not reach the game if you use a Mac or chose your own game folder.

## PKPal 1.0.0-pre1

The first test build of PKPal. PKPal, by a co-creator of Recompia. An independent project, not the official Recompia.

**You must own the game and supply your own dump of it, game update 3.0.0.** PKPal contains no game files.

### Highlights
- Added native play on Linux, Android, Windows and macOS, built on your own device from your own dump
- Added Link Play on the home network: PCs and phones find each other, nothing to type
- Added a new app icon on Android, with a choice of three in Settings under Look: leaf (the default), flower or bouquet
- Changed what a new player starts with: the plain game, with every extra off
- Added a garden look to the launcher, by day and by night, and three icons to choose from

### Good to know first
- This is a test build. Make a copy of your save before you bring it over
- The Windows and macOS versions are built, but we have not tested them. Please tell us how it went
- Install PKPal into a folder of its own, next to Recompia if you have it. PKPal is a separate app on Android too
- On a phone with a Recompia folder, the first start asks what to do: copy your save (the old folder stays whole), move everything, or start fresh
- The first setup is long: the game is compiled and its shaders are translated on your device. You can pause it
- Two devices with a copy of the same save cannot visit each other
- Everyone who plays together needs this version. PKPal does not meet players of Recompia

### Known issues
- On Linux, Mac and Android the game's movies are not shown yet
- On a touch screen, **Hold to Sort** in the bag does not react
- On Android, the phone's keyboard can cover the crafting search box
- The pause menu's small map can stay white if you open the menu within seconds of loading. Wait a little after loading before you open it

### Playing together
- Link Play has three choices: Off, Home network (the default) and Internet
- Internet play works only through a relay that you or a friend runs, or straight to the host. It is not encrypted
- Cloud Islands (experimental) works only with a server you run yourself

### Optional extras, off until you change them
- Faster walking and faster message text
- Sorting in the bag, storage box tabs and a search in the crafting screen
- Weather of your choice
- Cheats and an item editor. They change your save: back it up first
- Achievements read from your save, kept on your device

### Privacy
- No account, no telemetry and no public server
- The check for updates is off until you switch it on; the button always works

### Not included
- Game version 2.0.1a
- Co-op saves made with other projects. PKPal does not support them, and never deletes them

### Check your download
- Compare the file with `SHA256SUMS.txt` on the release page

# Changelog

Changes before PKPal 1.0.0, Recompia's own releases among them, are in [docs/recompia-changelog.md](https://github.com/jerbanpls/pkpal/blob/main/docs/recompia-changelog.md).

## PKPal 1.0.0

PKPal now has the mods and cheats of PKP2NX, and a Vanilla Mode without any.

**You must own the game and use your own copy of it, game update 3.0.0.** PKPal contains no game files.

**How to Update:** On a computer, open **Settings** in PKPal. Under **New versions**, press **Look for a new version now**, then **Download and install**. Close PKPal, open it again, and press **Finish update**. On Android, press **Check now** in the app's **Settings**, under **Updates**, then **Update to 1.0.0**. PKPal translates the game's code once more for the mods, so this takes longer than a small update. Your saves, your settings, and the finished shaders are kept. On Android, the game is built once more.

**What We Tested On:** Windows with Intel graphics, Linux with NVIDIA graphics, and a Razr 2024. We have no Mac and no PC with AMD graphics, so PKPal 1.0.0 is not tested on those. If something is wrong there, please [tell us](https://github.com/jerbanpls/pkpal/issues).

### New Mods and Cheats
All of them are off. Turn them on in the game's **Settings**, or in PKPal's **Settings** under **Gameplay**. They are new here, so back up your save first. [What each one does](https://github.com/jerbanpls/pkpal/blob/main/docs/mods.md).

| For | Mods |
|---|---|
| **Building** | Building Camera, Free Building, Undo, Look-At Info |
| **Getting Around** | Auto-Run, Minimap, Resident Finder, Pokedex Teleport, Go Home When Stuck, Skip the Title |
| **Keeping Track** | Daily Checklist, What's Missing, Item Finder, Legendary Tracker |
| **Storage** | Crafting Range, Cheaters Chest, Bigger Portal Pod, Bigger Stacks |
| **Pictures and Colors** | Free Photo Camera, Hide Screen Info, Camera Distance, Color Presets, Colorblind Assist |
| **Fun** | Play as a Resident, Resident Battle, Your Own Music, Longer Days |
| **Cheats** | Free Crafting, Gathering Boost, Longer Food Power-Ups, Water Gun Area, Finish Crafting Now, Building Time Skip |

### Vanilla Mode
- **One Switch for the Plain Game:** PKPal's **Settings**, under **Gameplay**. No mod or cheat runs while it is on, and your switches keep their settings.

### Playing Together
- **Cloud Islands With a VPN or Another Network:** The other players get the address that leads to your server, also after your network changes.
- **Link Play With a VPN or Virtual Machines:** **Home network** uses your home network card, not a VPN or a virtual one.
- **Wrong Certificate File:** PKPal says so when the file you choose for your Cloud Islands server is not its `ca.der`.
- **Visitors Can Build Everywhere on Android:** The app now has this switch, in its **Settings** under **Link Play**. Without it, a phone could not join a PC that had it on, and could only look around in the towns of a console. (Android)
- **Cloud Islands on Android:** You can copy the certificate file after you type the address of the server.
- **A Player Who Lost the Connection:** The place in the visit is free again after about half a minute on Linux, Android, and macOS.

### Saves
- **Save Now:** It says "Not saved" when a save was refused, for example on a full disk.
- **After a Failed Save:** An unfinished save is completed before anything new is written.
- **Read-Only Copies:** You can keep saving after you bring in a save from a read-only drive.
- **Safer Save Import:** A damaged or half-copied save is refused, and yours stays as it was. A save from a newer or modded game is taken.
- **Several Players on Android:** Importing a whole save folder replaces only the players in it. The other players on your phone keep their saves.
- **Moved Save Folder:** Fixed a save that was cut off and could not be finished after its folder was moved or copied.

### Slower Phones and PCs
- **PCs With Built-In Graphics:** A new install starts with the **Laptop** quality preset, which draws the game at 75% of the resolution. On our laptop with an Intel Core i3-1115G4, a town ran at about 24 frames per second in place of 22. PKPal's **Settings** change it back. If you already play, your settings stay as they are. (Windows and Linux)
- **8 GB Phones:** While you played, Android kept writing the busiest parts of the game's memory to the phone's storage. They now stay in memory. On our Razr 2024, that writing went from about 75 to 135 MB per second down to about 1 MB. (Android)
- **Performance Mode:** One switch in the app's **Settings**, under **Display**, raises the frame rate for a softer, blockier picture without cast shadows: on our Razr 2024 from about 11 to between 21 and 25 frames per second, standing in a town. It is off, and switching it off brings your own values back. (Android)

### Fixes
- **First Run in Set Up:** On Windows PCs with 16 GB of memory, Set up ended the game's hidden first run after a few seconds. That run finds shaders before you play, and now it takes its full minute. (Windows)
- **Mouse Indoors:** The mouse now turns the camera inside houses and rooms and when you look around, and a click uses your move there too.
- **Finish Update:** PKPal now checks for free disk space before it builds the game again. (Windows, macOS, and Linux)
- **Overlays and Recorders:** If another program's overlay keeps the game's graphics from starting, PKPal starts them once more without it. (Windows and Linux)
- **Controllers with Simple Triggers:** ZL and ZR now work on controllers whose triggers are plain buttons. (Android)
- **12 GB Phones with a Mali Graphics Chip:** They now use the memory savers however large their swap space is. (Android)
- **Outdated Graphics Data:** Fixed objects that could keep an old look on devices with 16 KB memory pages. We have no such device to check it on. (Android and macOS)
- **Saving While You Play:** After the pause menu had been open, the button that saves there could also save each time you picked something up. It now saves only while the pause menu is open.
- **Settings Pages in the Game:** Switching a mod with its own list off, for example Item Finder, and pressing Save could close the game. Its rows now also appear as soon as you switch it on.
- **Item Counts in Boxes:** The counts include every box that game update 3.0.0 has room for, and no longer show huge wrong numbers.
- **Pokedex Search:** Its button says "Search" again after the pause menu was open, not "Save".
- **Crafting Search in Link Play:** It is now off for the host too, as it already was for visitors.
- **Korean, Japanese, and Chinese Names:** The keyboard that asks for a name shows them, with a font from your own system, instead of "?".
- **Names the Game Does Not Take:** The keyboard now shows the game's reason when it asks again, for example a word it does not allow.
- **When Android Closes the Game:** The game's log ends with the reason Android gives, for example low memory. It stays on your phone. (Android)
- **Saves in iCloud Drive:** PKPal warns you when your save folder is there, because iCloud can rename or take away files while you play. (macOS)

## PKPal 1.0.0-pre6

This update fixes the same three game bugs as game update 3.0.1, makes setup faster, and lets you play sooner.

**You must own the game and use your own copy of it, game update 3.0.0.** PKPal contains no game files.

**You Do Not Need Game Update 3.0.1:** PKPal already fixes the three game bugs that it fixes. Stay on 3.0.0, because PKPal does not accept a 3.0.1 dump.

**How to Update:** Press **Update** in PKPal, then **Finish update**. PKPal translates the game's code once more for the fixes, so this takes longer than after the last updates. Your saves, your settings, and the finished shaders are kept. On Android, the game is built once more.

### The Three Bugs Fixed by Game Update 3.0.1
These are PKPal's own fixes for 3.0.0. They are always on and write nothing to your save.
- **Snowflake Party Cooking Pot:** You can now cook at it before you finish the request for the ordinary party cooking pot.
- **Professor Tangrowth's Accessory:** An accessory on him could stay on for good. You can now always take it off again.
- **100,000-Point Photo Challenge:** The English text said 10,000. It now says 100,000.

### All Systems
- **Missing Objects:** Fixed an object or effect that stayed missing until you restarted the game if it could not be loaded when memory ran short.
- **Storage Box Tabs:** Fixed items on a box's further pages that were hidden after you picked the box up and placed it again. Place a box to see them again.

### Windows, macOS, and Linux
- **Faster Setup:** Setup takes less time, especially on small PCs. It also uses one more processor thread on PCs with four. **Gentle build** works as before.
- **Play Sooner:** You can play before all shaders are ready. PKPal prepares the rest while it is open and you are not playing.
- **Faster Updates:** Updates join the game's parts faster, and the last step of setup shows how long it has been running.
- **Safer Save Backups:** PKPal never removes the backups you make yourself to make room for automatic ones.
- **Player List:** Fixed PKPal showing only one player if the list was damaged. It now finds the others again.
- **Repeated Shaders:** Fixed PKPal trying to add the same few shaders again after every game.
- **Update Progress:** Fixed the progress bar standing still for minutes during an update.
- **Stutter on Windows:** Fixed the game stuttering from its start until the world was loaded.
- **Clock on Windows:** Fixed the time in the game being an hour off in some countries.
- **Black Window:** Fixed the window staying black, with sound, after the graphics driver dropped it.
- **Silent Closing on Linux and Mac:** Fixed the game closing without a message when the graphics card stopped answering.

### Android
- **Save Folder:** Fixed import, export, and delete using the wrong folder if you had chosen a save folder of your own.
- **Rare Crash:** Fixed a very rare crash while the game moved its memory.

## PKPal 1.0.0-pre5

This update is about bugs: safer saves and settings, fewer freezes, and sound and buttons that keep working.

**You must own the game and use your own copy of it, game update 3.0.0.** PKPal contains no game files.

**How to Update:** Press **Update** in PKPal. Your saves, your settings, and the finished shaders are kept. If PKPal shows **Finish update**, press it. On Android, the game is built once more.

### All Systems
- Fixed: If the power failed or another program held a file while the game was saving, the save could end up part old and part new.
- Fixed: Settings, play time, and the player list could be lost if the power failed while they were being saved.
- Fixed: A very quick button or key press could be missed when the game runs slowly.
- Fixed: With FSR 3 or DLSS, some surfaces and the marker on the ground that shows where something will go could flicker.
- Fixed: The picture could freeze for good after the graphics card ran short of memory or stopped answering.
- Fixed: Objects that did not fit in the graphics memory for a moment stayed missing until you started the game again.
- Fixed: The game stayed silent if your headphones or speakers were not ready when it started, or were unplugged while you played.
- Fixed: On Linux, Mac, and Android, the game could freeze when the device's clock was set back.
- Fixed: A changed walking speed or text speed did not work until the next start when you use player profiles.
- Fixed: In Link Play, a player whose connection broke off could stay in the group.

### Windows, macOS, and Linux
- Fixed: Updates could fail when PKPal is on an exFAT drive, and an update that was cut off could leave PKPal unable to start.
- Fixed: After you added a newer game update, PKPal could build that one but start the older one.
- Fixed: On Windows, Set up could stop for good at "Putting the game together" in the first hours after a release, depending on your time zone.
- Fixed: A backup made right after a crash could hold an unfinished save.
- Fixed: **Alt+Enter** did not go back to exclusive full screen if you had chosen it.
- Fixed: One line PKPal did not know in the controls file put every setting in it back to normal.
- Fixed: On a Mac with an Apple chip, the game could close when it connected to a Cloud Island.
- Fixed: On a Mac, the sound device you chose was not used.

### Android
- Fixed: PKPal could call a complete **.nup** file incomplete and refuse to set up the game.
- Fixed: Android could close the game soon after you switched to another app. A small notification now shows while the game runs, and a tap on it takes you back.
- Fixed: You could start the game while a save was still being imported, which could mix two saves. **Play** now waits.
- Fixed: On Android 11 and 12, PKPal could say that the graphics driver keeps failing after good starts.
- Fixed: PKPal could close by itself when new shaders were ready while you used another app.
- Fixed: After you opened or closed a folding phone while playing, the text and menus could stay blurry.
- Fixed: A new player did not get the phone's own menu setting, and renaming a player replaced the nickname they had chosen.

### Known Issues
- Phones with 8 GB of memory run the game slowly, especially in busy towns.
- On slower PCs and phones, the first picture can take up to a minute after you press **Play**.
- The small map in the pause menu can stay white if you open the menu right after loading. Wait a few seconds first.

Found something else? Tell us on [GitHub](https://github.com/jerbanpls/pkpal/issues) and add the file from **Save logs for a bug report**.

## PKPal 1.0.0-pre4

This update shows the game's movies on every system and makes playing with your fingers much better.

**You must own the game and use your own copy of it, game update 3.0.0.** PKPal contains no game files.

**How to Update:** Press **Update** in PKPal. Your saves, your settings, and the finished shaders are kept. If PKPal shows **Finish update**, press it. On Android, the game is built once more.

### Android
- Added: The game's movies are shown.
- Added: **Edit layout** for the round buttons of the full touch screen mode. Move and resize each one. Wide, normal, and upright screens each keep their own layout.
- Added: Names under those buttons, and a short vibration when you press them. You can switch both off.
- Added: Frame generation, off by default. It shows extra frames between the game's own, so movement looks smoother. It needs the **Lossless.dll** file from your own copy of Lossless Scaling; PKPal does not contain it. Choose the file in **Settings**. It works only while you play and not with HDR, and it uses more battery.
- Improved: In the full touch screen mode, the walking stick stays where your thumb lands, running no longer stops when your thumb wobbles, and the camera follows your finger.
- Improved: Lists in the game's menus follow your finger and roll on after a swipe.
- Improved: The message about a hot phone now says how far the phone has slowed itself down.
- Fixed: The number on an item could float away from it while you moved items in the bag.
- Fixed: Round buttons could cover each other on some screen shapes.
- Fixed: The phone's keyboard could cover the text you typed, for example in the crafting search.
- Fixed: A button could jump if you moved it with two fingers in **Edit layout**.
- Fixed: On phones with a PowerVR graphics chip, the picture could flicker and freeze.

### Windows
- Fixed: The first click on **Play** after a game could do nothing.

### Linux and Mac
- Added: The game's movies are shown.
- Fixed: On some AMD handhelds with Linux, FSR 3 filled the picture with colored noise.

### All Systems
- Fixed: After a message closed, the camera sometimes did not turn with the mouse or your finger until you opened and closed a menu.
- Fixed: **Hold to Sort** in the bag did not work with a finger. Hold it to sort. With **Sort button in the bag and containers** switched on, a tap or a click is enough.
- Fixed: Towns could stop loading at very high picture sizes, such as 4K, on graphics cards with 8 GB or more.
- Fixed: PKPal's messages could disappear when the screen switched between HDR and normal colors.
- Improved: Error messages from the game now appear on the screen.
- Improved: A **Look sensitivity** above 1 now turns the camera faster. If you had it above 1 before, you may want to lower it.
- Added: You can switch off the "Preparing shaders" message, in the game under **Settings > Graphics** or in PKPal's settings.
- Added: The frame rate counter can show the input lag. Set its detail to **Full**. Not every graphics driver can measure it.

### Known Issues
- When the game runs slowly, it can miss a very quick button tap. Hold the button a little longer.
- Phones with 8 GB of memory run the game slowly, especially in busy towns.
- On slower PCs and phones, the first picture can take up to a minute after you press **Play**.
- The small map in the pause menu can stay white if you open the menu right after loading. Wait a few seconds first.

Found something else? Tell us on [GitHub](https://github.com/jerbanpls/pkpal/issues) and add the file from **Save logs for a bug report**.

## PKPal 1.0.0-pre3

This update makes PKPal safer for your saves on Android, keeps your PC usable during Set up, and fixes the launcher on small Windows screens.

**You must own the game and use your own copy of it, game update 3.0.0.** PKPal contains no game files.

**How to Update:** Press **Update** in PKPal. Your saves, your settings, and the finished shaders are kept. If PKPal shows **Finish update**, press it. On Android, the game is built once more. From 1.0.0-pre2 that took about a minute on our phone, from 1.0.0-pre1 about an hour.

### Android
- Fixed: You could replace or delete saves, or update PKPal, while the game was still open in the background. That could cost you progress. PKPal now asks you to close the game first.
- Fixed: A save from another player on a PC did not show up in the game after you imported it.
- Fixed: The touch buttons disappeared when some gaming mice or keyboards were connected.
- Fixed: An update could stay on "Installing update" forever if you switched to another app.
- Improved: The game uses less battery while it waits in the background.

### Windows
- Fixed: PKPal froze for a few seconds after you pressed **Play**.
- Fixed: A black window flashed up when PKPal opened or the game started.

### Windows, Linux, and Mac
- Improved: Set up leaves room for your other programs. If memory runs short, it waits and goes on by itself.
- Fixed: On small screens, parts of the PKPal window and the game window were out of view.
- Fixed: The picture stayed blurry after you changed the quality from Steam Deck, Legion Go S, or Laptop to a higher one.
- Fixed: Friends could be turned away with "wrong password" when you hosted a game.

### All Systems
- Fixed: Importing a save left out a small part of it.
- Fixed: PKPal now tells you when the game stopped because of an error.

### Known Issues
- On Linux, Mac, and Android, the game's movies are not shown yet.
- When the game runs slowly, it can miss a very quick button tap. Hold the button a little longer.
- Phones with 8 GB of memory run the game slowly, especially in busy towns.
- On slower PCs and phones, the first picture can take up to a minute after you press **Play**.
- On Windows, the first click on **Play** after a game may do nothing. Move the mouse a little and click again.
- On a touch screen, **Hold to Sort** in the bag does not react.
- On Android, the phone's keyboard can cover the crafting search box.
- On Android, a button can jump if you move it with two fingers in **Edit layout**. Use one finger.
- The small map in the pause menu can stay white if you open the menu right after loading. Wait a few seconds first.

Found something else? Tell us on [GitHub](https://github.com/jerbanpls/pkpal/issues) and add the file from **Save logs for a bug report**.

## PKPal 1.0.0-pre2

This update fixes the problems found in the first test build. **If you play on Windows, you need this version.**

**You must own the game and use your own copy of it, game update 3.0.0.** PKPal contains no game files.

**How to Update:** Press **Update** in PKPal. Your saves, your settings, and the finished shaders are kept. If the game used to freeze on your first visit to a town, press **Set up again** once. On Android: install the update and open PKPal. It tells you if there is one more step.

### Windows
- Fixed: Set up stopped right away with the message "Parts of the package are missing".
- Fixed: The game could not find its files if you chose your own game folder.
- Fixed: After some updates, PKPal kept using the old version of the game.
- Fixed: The picture could freeze for more than a second when many new things appeared at once.
- Improved: On PCs with a smaller processor, houses and ground appear sooner when you visit a town for the first time.
- Improved: On PCs with a smaller processor, your other programs keep responding while you play.

### Android
- Fixed: Phones with 8 GB of memory now use the low-memory settings, as intended.

### Windows, Linux, and Mac
- Fixed: On PCs with a basic graphics chip, the game could freeze for up to 10 seconds on your first visit to a town.
- Fixed: Updates did not reach the game if you use a Mac or chose your own game folder.

## PKPal 1.0.0-pre1

The first test build of PKPal. PKPal, by a co-creator of Recompia. An independent project, not the official Recompia.

**You must own the game and supply your own dump of it, game update 3.0.0.** PKPal contains no game files.

### Highlights
- Added native play on Linux, Android, Windows, and macOS, built on your own device from your own dump
- Added Link Play on the home network: PCs and phones find each other, nothing to type
- Added a new app icon on Android, with a choice of three in Settings under Look: leaf (the default), flower, or bouquet
- Changed what a new player starts with: the plain game, with every extra off
- Added a garden look to the launcher, by day and by night, and three icons to choose from

### Good to Know First
- This is a test build. Make a copy of your save before you bring it over
- The Windows and macOS versions are built, but we have not tested them. Please tell us how it went
- Install PKPal into a folder of its own, next to Recompia if you have it. PKPal is a separate app on Android too
- On a phone with a Recompia folder, the first start asks what to do: copy your save (the old folder stays whole), move everything, or start fresh
- The first setup is long: the game is compiled and its shaders are translated on your device. You can pause it
- Two devices with a copy of the same save cannot visit each other
- Everyone who plays together needs this version. PKPal does not meet players of Recompia

### Known Issues
- On Linux, Mac, and Android the game's movies are not shown yet
- On a touch screen, **Hold to Sort** in the bag does not react
- On Android, the phone's keyboard can cover the crafting search box
- The pause menu's small map can stay white if you open the menu within seconds of loading. Wait a little after loading before you open it

### Playing Together
- Link Play has three choices: Off, Home network (the default), and Internet
- Internet play works only through a relay that you or a friend runs, or straight to the host. It is not encrypted
- Cloud Islands (experimental) works only with a server you run yourself

### Optional Extras, Off Until You Change Them
- Faster walking and faster message text
- Sorting in the bag, storage box tabs, and a search in the crafting screen
- Weather of your choice
- Cheats and an item editor. They change your save: back it up first
- Achievements read from your save, kept on your device

### Privacy
- No account, no telemetry, and no public server
- The check for updates is off until you switch it on; the button always works

### Not Included
- Game version 2.0.1a
- Co-op saves made with other projects. PKPal does not support them, and never deletes them

### Check Your Download
- Compare the file with `SHA256SUMS.txt` on the release page

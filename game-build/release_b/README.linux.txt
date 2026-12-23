PKPal @VERSION@ for Linux, SteamOS and the Steam Deck

You must own the game and supply your own dump of it, game update 3.0.0. No game file is in this package.

1. You need a 64-bit PC and a Vulkan 1.3 driver: Mesa's AMD and Intel drivers or NVIDIA's own.
2. Run @LAUNCHER@ and choose your dump: a folder with base/ and updates/, or a .nup or .nx file.
3. Press Set up. It compiles the game and translates its shaders on this PC. You can pause and continue later.
4. Press Play. The game runs natively: no Proton, no Wine.

From Steam (Game Mode on the Deck): use Add to Steam in the launcher's Settings, or add @LAUNCHER@ as a non-Steam game with no launch options.

Updating: extract the new release over your install. If the update changes the game code, the launcher asks to build it again. Your shaders
and saves are kept.

Playing together, all steps and help: https://github.com/jerbanpls/pkpal/blob/main/docs/guide.md
Problems: https://github.com/jerbanpls/pkpal/issues

PKPal, by a co-creator of Recompia. An independent project, not the official Recompia.
Licences: LICENSE.txt and licenses/.

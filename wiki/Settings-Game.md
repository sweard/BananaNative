# Settings: Game

The **Game** tab of a game's page holds the options that belong to that game: its own switches, game language, cheats, and for some games time of day or a choice of edition. The speed and picture settings are on the **Picture** and **Speed** tabs ([Settings: Performance](Settings-Performance)); controller settings are in [Settings: Controls](Settings-Controls). These rows apply at the next start unless a row says otherwise.

<!-- TODO screenshot: a game page, Game tab, Game options and Controls sections -->

Rows appear only when the game's profile has them. If this app has no profile for a game at all, its page shows only **Saves** and **Files and setup**, with a line saying the game is not in this build (Settings > About lists the games this build includes).

For a recognized dump without a profile, **Files and setup > Bring-up survey** writes a report and a provisional profile beside the game files. A developer can use those files to build and test support for the title.

## Switch 2 Edition

- **What it does:** shown for a game that has a Switch 2 Edition in the dump (Super Mario Bros. Wonder, `040015100B514001`). **Off:** Play starts the Switch game. **On:** Play starts the Switch 2 Edition, which has its own pack.
- **When to toggle:** when you want the edition. The save is shared between the two.
- **What to expect:** the edition needs a dump folder that holds it; a `.nup` has only the original program (see [First start and Prepare](First-Start-and-Prepare)).
- **Default:** off.

## Shaders while playing
- **What it does:** a Switch 2 game builds missing shaders on the phone while you play, with a "Building shaders" label ([Live shader building](Live-Shader-Building)). It is on the game's page under **Advanced** and applies at the next start.
- **When to toggle:** off if you want the game to wait for a complete shader library (**Build shaders**, or an imported library) before it starts.
- **Default:** on.

## Game options

### Full vegetation
- **What it does:** Ocarina of Time (`0400486024DEC000`) only. **On:** all grass and foliage. **Off:** less grass and foliage, less GPU work.
- **When to toggle:** turn it off if the game is too slow. The game's page recommends it off on a phone with Qualcomm's driver (see the Recommended card).
- **Default:** on, unless the recommendation says otherwise.

### Hidden layers off (Experimental)
- **What it does:** skips drawing layers that the picture covers anyway ("Skips layers drawn over later"). Off: "Draws every layer".
- **What to expect:** the layers were judged hidden by eye in a few places only; expect mistakes. Shown for Ocarina of Time.
- **Default:** off.

### The game's own switches
Ocarina of Time has these, each with a line saying what it does. They apply at the next start. A row that needs the game's code patched shows "Needs an update of the game (Files and setup > Update)" until you run that update.

| Row | What the app says | Notes |
|---|---|---|
| **Max resolution** | Keeps the 3D scene at full size: sharper, more GPU work. Best with Resolution > Quality | turns on Texture pool ×2 with it |
| **Texture pool ×2** | Twice the game's starting graphics memory. Max resolution needs it | |
| **Unlocked frame rate** | Game logic follows real time, so speed holds when fps changes. Does not raise fps | |
| **Keep cave walls (Qualcomm)** | Fixes walls, rocks and trees that vanish with Qualcomm's driver (Death Mountain Trail, the Deku Tree, Hyrule Field). Costs about 3 fps in the field on an Odin 3; try it if you see holes. No effect on Turnip | |

**Unlocked frame rate** is on by default for compatible packs. It lets you choose 40 or 45 fps without the cap rounding down to 30. The other options start off. Your saved choices take precedence. See the game's page in [Games](Games) for the current state.

### Cheats
Every game has a **Cheats** row: import a cheat file for it. A game with cheats (some come with the app, such as Ocarina of Time's) has a **Cheats** switch (off by default) and a **Cheat files** sheet. See [Cheats](Cheats).

### Link Play
- Pokémon Pokopia (`0400A3A01EE4C000`) has a **Link Play** row: an opt-in way for the phone to join a world hosted on a PC (in Recompia). You enter the host's IPv4 address, and for Internet / Tailscale its room code. It applies at the next start; the choices are **Off**, **Join PC host** (shown as **Join PC host - same Wi-Fi** or **Join PC host - Internet / Tailscale**) and, experimental, **Host a world**, where this phone hosts and shows its address (see [Multiplayer](Multiplayer)). In the game you then use PC > Link Play > Local connection > Visit.

### Online events (Pokopia, experimental)
- **What it does:** Pokémon Pokopia (`0400A3A01EE4C000`) only. Tells the game it is online (the network clock too), so events that need a connection the first time, such as Apples to Applin (2026-11-16 to 2026-12-01), can start. Nothing is sent: no network is used.
- **What to expect:** some events start, not all (the game checks more than we answer). It shows only on the game's page, not in the in-game panel. Applies at the next start.
- **Default:** off.

### Companions

On a dual-screen handheld, select the game, then open **Options → Game → More → Companions → Import ZIP**. Choose a compatible `.dsmod.zip` for the installed game build. You can use [Eden Duo releases](https://github.com/igawa6/eden-duo-companions) or custom companions. If the package includes native code, confirm the import only if you trust the source. It can read or change your files and saves. The companion starts on the second built-in display the next time you play. Return to this menu to turn it off or remove it. A ZIP can hold a companion for both the Switch 2 Edition and the original game. If you play both, import it once with the **Switch 2 Edition** switch on and once with it off.

For Switch 2, import a ZIP built for that edition. Portable panels magnify parts of the live game picture. Tap a tile or the top-right button to switch views. Drag in Focus to pan. Buttons send controller input, so they also affect the main screen. If a menu hides the HUD, use Full View until play resumes.

- **Pokémon Pokopia 3.0.0** shows a terrain map, inventory, habitat hints and residents. Tap a home or resident to locate it, or tap the map to pin a point. The map follows your outdoor position. **Last save** means the journal is showing saved data.
- **Mario Kart World 1.9.0** with the native race board 1.1.0 supports 24-kart single-player races. Tap **Standings** for the full field or **Race map** to return. The mint Y marks your kart and the blue 1 marks the leader. The map can use a trace of the leader’s path when the circuit is unknown. Kart numbers identify racers for the duration of a race.
- [Mario Kart 8 Deluxe companion 1.0.3](https://github.com/igawa6/eden-duo-companions/releases/tag/mario-kart-8-deluxe-1.0.3) supports game builds 4.0.0 and 4.0.1. Tap the map to switch to the horn. Hold the map to change the theme.
- [Link’s Awakening companion 1.0.1](https://github.com/igawa6/eden-duo-companions/releases/tag/links-awakening-1.0.1) is experimental. The map and inventory reader still need device testing. Equipping gear and changing map pins are unavailable.

These are examples. Packages requiring a runtime newer than 13 or an unverifiable build are rejected. Some widgets and actions are unsupported. A few native packages, such as Metroid Dread 1.0.1, can be imported but do not start because they need a map feature this app does not have. The game still runs without a second display.

### Mods (experimental)
- **What it does:** imports a mod (a .zip of replacement files) and lays it over the game's data at the start. See [Mods](Mods).
- **Default:** none installed.

### Game language
- **What it does:** the language the game starts in. **Phone's language · …** (the default) follows the phone when the game offers that language, else English (US); or pick one of the game's own languages. The list is the game's own.
- **When to toggle:** if the game shows the wrong language, or you want it in another one.
- **Default:** the phone's language.

### Cover image
- **What it does:** **Set cover image** lets you use your own picture as the game's tile on Home and on its page. Pick a picture, then move it under the square frame (drag, pinch to zoom; with a controller the D-pad or left stick moves, L1 / R1 zooms, A confirms, B cancels) and tap **Use this**. **Reset cover** goes back to the game's own picture.
- **Where it is kept:** a small copy (at most 1024 px) inside the app. Your picture file and the game's files are not changed.
- **Default:** the game's own picture.

### Time of day
- **What it does:** for a game whose day and night cycle follows its clock (Pokopia), **Pick a date and time…** gives the game that time at its next start, or **The phone's clock** (default). The phone's own clock is never changed. It is one setting for the app, in Settings > While playing as well as on the game's page.

## Controls

Rumble, Button mapping, Motion sensitivity and Button layout are described in [Settings: Controls](Settings-Controls).

## Sources

`GameSettings.java`, `CheatsUi.java`, `LinkPlay.java`, `GameLanguage.java`, `TimeOfDay.java`, `Edition.java`, `dm/games/0400486024DEC000/game.tsv` (`option` rows), `Profile.java`.

# Banana Native NPU

This fork adds FSR 4 upscaling and 2× frame generation on Snapdragon 8 Elite Gen 5 phones (SM8850, HTP v81). This build uses [Vela v0.35.0](https://github.com/zrprod9-cmyk/vela/tree/v0.35.0) with **MLFI FG2** on the NPU and **Fast Hardware** on GPUs with compatible QCOM block matching.

**[Download the Native FG + MLFI FG2 preview for 8e5 (e0cafdcd, 127.9 MiB)](https://github.com/sweard/BananaNative/releases/download/npu-8e5-e0cafdcd/banana-native-npu-e0cafdcd-8e5.apk)** · [Release notes and SHA-256](https://github.com/sweard/BananaNative/releases/tag/npu-8e5-e0cafdcd) · [Build instructions](android/README.md#local-vela-npu-build-for-sm8850)

The linked preview predates the Vela v0.32.1 changes. This Android 13+ build shows `android@e0cafdc` in the launcher and in-game overlay. You can install it directly over [the 70ae151e preview](https://github.com/sweard/BananaNative/releases/tag/npu-8e5-70ae151e). It keeps the same signing certificate and raises the version code to 2. The app appears as **Banana Native NPU** (`dev.nxnative.android`) and can coexist with the [upstream release](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative).

**Native FG is included in this APK.** In *Fire Emblem Fortune's Weave* 1.1.1, choose **FSR 4 (NPU)** for upscaling and **Native FG** for GPU frame generation using the game's motion vectors and depth. For NPU frame generation, choose **MLFI FG2** instead.

## NPU features

| Setting | What to choose |
|---|---|
| Game upscaler | **FSR 4 (NPU)** on games with `dlss_standin 1`. The six upscaling graphs and five quality presets are unchanged. |
| Frame generation | **MLFI FG2** generates one intermediate frame per eligible pair. Previous MLFI Fused and RIFE selections now use FG2. Native FG requires a supported game profile. Off and LSFG remain available. |
| [Frame generation latency](android/README.md#fg2-response-modes) | For **MLFI FG2**, choose **Default (balanced)**, **Fast**, **Instant** or **Max Smooth**. Set a global default in Settings or override it for one game in Game settings or the in-game panel. |
| NPU scheduling | For MLFI FG2, start with **Auto**. Plan B allows concurrent submission with 4 HVX threads for upscaling and 2 for frame generation. |

Auto selects plan B and keeps it as load and temperature change. The runtime can fall back to serial execution if the device rejects concurrent dispatch. The [scheduling table](android/README.md#local-vela-npu-build-for-sm8850) covers the four manual plans, the optional **Adaptive** mode and serial fallback.

FG2 pauses inference on still frames, resumes when the picture changes and checks for horizontal pans before treating a large change as a scene cut. It uses Edge Snap to refine motion boundaries. *Fire Emblem Fortune's Weave* has been tested with FG2. Other NVN profiles offer it experimentally unless they set `vela_fg 0`.

### What we tested

- **Native FG with FSR 4.** On the X9U, the [Fire Emblem device check](dm/games/04007EF01F8AE000/README.md#native-fg-with-fsr-4-on-x9u) confirmed that the GPU used game motion vectors and depth, composited the UI and ran the cut guard. FSR 4 continued to run on the NPU.
- **On device, before removing the other models.** In *Fire Emblem Fortune's Weave* 1.1.1 on the OPPO X9U with Turnip v27.0.0-R3, FG2 displayed about 60 FPS from 30 game FPS. At 120 Hz, [pacing changes](dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5-device-results) raised the share of frames displayed exactly two refreshes apart from 88.9% to 97.9%. Median submission-to-display latency for original frames rose by 3 ms. [Follow-up tests](dm/games/04007EF01F8AE000/README.md#vela-0280-phase-5b-device-results) still showed variable 1% lows.
- **Earlier FG2 preview (`461e277b`).** All 390 [offscreen checks](android/VELA_TODO.md#5-improve-120-hz-pacing-and-evaluate-latency-modes--p1) passed with simulated NPU execution. Those checks covered the previous APK with MLFI FG2 as its only NPU interpolation model.

### Earlier preview highlights

The `46ee6b3a` preview lets *Fire Emblem Fortune's Weave* 1.1.1 [reuse its prepared code](docs/reference/packing.md#unrelated-games-rewrite-their-code-after-a-monolith-frame-rate-update) when the Monolith frame rate detector changes, including the 4:3 and 21:9 variants. Its Vulkan shader library version was `f26831b9b5fe`. The [earlier NPU and LSFG comparison](dm/games/04007EF01F8AE000/README.md#local-android-npu-test) covers frame colors and performance with Turnip v32.

### Xenoblade Chronicles 2 – Nintendo Switch 2 Edition

The NPU preview includes experimental support for **version 3.0.1** of the main game and *Torna – The Golden Country*.

- **Frame rate and resolution.** The game defaults to 30 FPS to reduce heat and advances two engine ticks per frame. Phone optimized fits the 16:9 picture to the display. Handheld uses a 1920×1080 output buffer. Docked keeps the original settings.
- **Upscaling.** GSR 2 can output [1080p directly in Handheld or 1440p on a compatible phone display](dm/games/0400E95004038001/README.md#gsr-2-output-on-the-test-phone). Phone optimized also offers [1080p + SGSR 1](dm/games/0400E95004038001/README.md#optional-1080p--sgsr-1) with FSR 4 (NPU) or GSR 2.
- **Rendering fixes.** The [Torna opening](dm/games/0400E95004038001/README.md#torna-expansion-opening-picture-resolved) now shows the map behind the title. The [field lighting fix](dm/games/0400E95004038001/README.md#field-lighting-after-loading-a-save) removes dark patches on the road and cliff after loading a save. Both fixes were tested on Turnip.
- **Vulkan memory.** An opt-in setting released 543 MiB of replaced render targets in a [field test on the OPPO X9U](dm/games/0400E95004038001/README.md#main-story-field-after-loading-a-save). Fast travel, later battles and longer sessions still need testing.

---

<p align="center"><img src="android/images/logo.svg" alt="Banana Native logo" width="128"></p>

# Banana Native

Banana Native runs Switch and Switch 2 games from your own dumps on Android phones. Like Wine, it emulates no hardware: the
game's own ARM64 code runs on the phone's CPU, Banana Native supplies the system services it calls and translates its
graphics to Vulkan. It is an Android port of [nxnative](https://github.com/seedds/nxnative) by seedds.

> [!NOTE]
> Unofficial and experimental. Not affiliated with Nintendo, nxnative or Eden. The project contains no Nintendo code,
> firmware or keys and decrypts nothing: it reads only a dump of a game you own, made from your own console. Most of the
> code was written with an AI coding assistant (Claude) and tested by hand. [More](docs/players/about.md).

## Games

The APK includes **24 Switch 2 games** and **96 Switch games**. Select a title for its test results and known issues.
Supported games have reached gameplay. [Experimental games](docs/guides/experimental-games.md) may stop at startup or have graphics or performance problems.
A version starting with `v` is a package revision. The app checks your dump against the listed builds.

### Switch 2

| Game | Versions | Status | Notes |
| --- | --- | --- | --- |
| [Donkey Kong Bananza](dm/games/040074A01BF12000/README.md) | v458752 | Supported | 30 fps |
| [Fire Emblem Fortune's Weave](dm/games/04007EF01F8AE000/README.md) | 1.1.0 | Supported | Use Turnip on Adreno 740. Native 4:3 available. |
| [Hyrule Warriors: Age of Imprisonment](dm/games/04003F40232DE000/README.md) | 1.0.3 | Supported | 35-56 fps in field and battle tests on Turnip. |
| [Mario Kart World](dm/games/0400C3F00006E000/README.md) | 1.8.0, 1.9.0 | Supported | Use RAM Saver on 12 GB devices. A cooler is recommended. |
| [Mewgenics](dm/games/04009B802881A000/README.md) | 1.1.21220 | Supported | Needs 8 GB of RAM. Use RAM Saver on devices with 12 GB or less. Up to 120 fps where the display allows it. Touch works as a mouse. |
| [Pokémon Pokopia](dm/games/0400A3A01EE4C000/README.md) | 2.0.1, 3.0.0 | Supported | About 60 fps on the tested device. |
| [Star Fox](dm/games/0400E88025B1A000/README.md) | 1.2.0 | Supported | Turnip recommended. |
| [Xenoblade Chronicles X: Definitive Edition - Nintendo Switch 2 Edition](dm/games/0400453019AA8001/README.md) | 2.0.0 | Supported | Opening at 60 fps in handheld mode. Turnip recommended. |
| [ELDEN RING Tarnished Edition](dm/games/0400F5802371E000/README.md) | 1.0.1 | Experimental |  |
| [Fast Fusion](dm/games/040041E0212AE000/README.md) | v262144 | Experimental | Menus and races on both system and Turnip drivers. |
| [Kirby Air Riders](dm/games/040077201BE50000/README.md) | 1.3.3 | Experimental |  |
| [Kirby and the Forgotten Land - Nintendo Switch 2 Edition](dm/games/04004D300C5AE001/README.md) | 1.1.0 | Experimental | Includes Star-Crossed World. Select the Switch 2 Edition in game settings. |
| [Mario Tennis Fever](dm/games/0400D4201C6EA000/README.md) | 1.1.1 | Experimental | 60 fps on Turnip. Some Qualcomm drivers stall. |
| [Nintendo Switch 2 Welcome Tour](dm/games/040057C02159A000/README.md) | v262144 | Experimental |  |
| [Orbitals](dm/games/040032B023CA4000/README.md) | 1.1.2.0 | Experimental | Play Local needs two controllers. |
| [Persona 3 Reload (Nintendo Switch 2)](dm/games/040091C0232EE000/README.md) | v262144 | Experimental | Reached Iwatodai Station with prebuilt shaders. About 30 fps on Turnip and 5 fps on Qualcomm. Lighting issues on Turnip. |
| [Splatoon Raiders](dm/games/0400380020056000/README.md) | v65536 | Experimental | Boots, but frame rates are too low for play. |
| [Super Mario Bros. Wonder - Nintendo Switch 2 Edition](dm/games/040015100B514001/README.md) | 1.2.1 | Experimental | First course reached at 30 fps. |
| [Super Mario Odyssey - Nintendo Switch 2 Edition](dm/games/0400000000010000/README.md) | 1.4.1 | Experimental |  |
| [The Duskbloods Network Test](dm/games/0400D1D02399A000/README.md) | 0.900.0 | Experimental |  |
| [The Legend of Zelda: Ocarina of Time](dm/games/0400486024DEC000/README.md) | 1.1.1 | Experimental | First launches can take several minutes while the pipeline cache fills. |
| [The Legend of Zelda: Tears of the Kingdom - Nintendo Switch 2 Edition](dm/games/0400F2C0115B6001/README.md) | 1.4.3 | Experimental |  |
| [Xenoblade Chronicles 3 - Nintendo Switch 2 Edition](dm/games/040074F013262001/README.md) | 3.0.0 | Experimental | Turnip recommended. |
| [Xenoblade Chronicles 2 - Nintendo Switch 2 Edition](dm/games/0400E95004038001/README.md) | v1114112 | Bring-up | Turnip recommended. |
| [Yoshi and the Mysterious Book](dm/games/0400245021D2C000/README.md) | 1.0.2 | Experimental |  |

<details>
<summary><strong>Switch games (96)</strong> - expand the list</summary>

| Game | Versions | Status |
| --- | --- | --- |
| [DRAGON BALL FighterZ](dm/games/0100A250097F0000/README.md) | 1.33 | Supported |
| [13 Sentinels: Aegis Rim](dm/games/01003FC01670C000/README.md) | 1.10 | Experimental |
| [Advance Wars 1+2: Re-Boot Camp](dm/games/0100300012F2A000/README.md) | 1.0.0 | Experimental |
| [Animal Crossing: New Horizons](dm/games/01006F8002326000/README.md) | 3.0.3 | Experimental |
| [ASTRAL CHAIN](dm/games/01007300020FA000/README.md) | 1.0.1 | Experimental |
| [Batman: Arkham Knight](dm/games/0100ACD0163D0000/README.md) | 1.0.5 | Experimental |
| [Battle Brothers](dm/games/0100C5000F294000/README.md) | 1.14.0 | Experimental |
| [Captain Toad: Treasure Tracker](dm/games/01009BF0072D4000/README.md) | 1.4.2 | Experimental |
| [CAPTAIN TSUBASA 2: WORLD FIGHTERS](dm/games/01009720213B0000/README.md) | 1.0.6 | Experimental |
| [Castlevania: Belmont's Curse](dm/games/0100BA4026E94000/README.md) | 1.1.0 | Experimental |
| [Chained Echoes](dm/games/0100C510166F0000/README.md) | v1310720 | Experimental |
| [Crash Team Racing Nitro-Fueled](dm/games/0100F9F00C696000/README.md) | 1.0.15 | Experimental |
| [CRISIS CORE -FINAL FANTASY VII- REUNION](dm/games/01004BC0166CC000/README.md) | 1.0.0 | Experimental |
| [DAVE THE DIVER](dm/games/010097F018538000/README.md) | 1.0.6.1267 | Experimental |
| [Demon Slayer -Kimetsu no Yaiba- The Hinokami Chronicles 2](dm/games/0100AD80208A8000/README.md) | 1.80 | Experimental |
| [Diablo III: Eternal Collection](dm/games/01001B300B9BE000/README.md) | 2.7.7.92380 | Experimental |
| [Digimon Story Time Stranger](dm/games/010062E01FE0C000/README.md) | 1.2.2 | Experimental |
| [Double Dragon Revive](dm/games/01006AE02236C000/README.md) | 1.0.0, v65536 | Experimental |
| [DRAGON BALL Z: KAKAROT + A NEW POWER AWAKENS SET](dm/games/010051C0134F8000/README.md) | 1.70 | Experimental |
| [DRAGON BALL: Sparking! ZERO](dm/games/010035F022078000/README.md) | 2.0.76, 1.0.0 | Experimental |
| [DRAGON QUEST III HD-2D Remake](dm/games/01003E601E324000/README.md) | 1.1.2 | Experimental |
| [DRAGON QUEST VII Reimagined](dm/games/0100A9D01C446000/README.md) | 1.2.0, 1.0.0, 1.1.0 | Experimental |
| [EA SPORTS FC 27](dm/games/0100C49025D3E000/README.md) | v393216, v458752, v524288 | Experimental |
| [FANTASIAN Neo Dimension](dm/games/01001BB01E8E2000/README.md) | 1.0.0, 1.0.2 | Experimental |
| [FANTASY LIFE i: The Girl Who Steals Time](dm/games/0100755017EE0000/README.md) | 1.5.0, 2.2.0 | Experimental |
| [FINAL FANTASY (Pixel Remaster)](dm/games/01000EA014150000/README.md) | 1.2.0 | Experimental |
| [FINAL FANTASY RESONANCE](dm/games/0100606026F12000/README.md) | 1.0.1 | Experimental |
| [FINAL FANTASY XII THE ZODIAC AGE](dm/games/0100EB100AB42000/README.md) | 1.1.0 | Experimental |
| [Fire Emblem Engage](dm/games/0100A6301214E000/README.md) | 2.0.0 | Experimental |
| [Fire Emblem: Three Houses](dm/games/010055D009F78000/README.md) | 1.2.0 | Experimental |
| [Hogwarts Legacy](dm/games/0100F7E00C70E000/README.md) | 1.0.5 | Experimental |
| [Hyrule Warriors: Age of Calamity](dm/games/01002B00111A2000/README.md) | 1.3.0 | Experimental |
| [Kirby and the Forgotten Land](dm/games/01004D300C5AE000/README.md) | 1.1.0 | Experimental |
| [Kirby Star Allies](dm/games/01007E3006DDA000/README.md) | v393216 | Experimental |
| [Kirby's Return to Dream Land Deluxe](dm/games/01006B601380E000/README.md) | 1.0.0 | Experimental |
| [LEGO 2K Drive](dm/games/0100739018020000/README.md) | 1.17 | Experimental |
| [LEGO CITY UNDERCOVER](dm/games/010085500130A000/README.md) | 1.0.3 | Experimental |
| [LEGO MARVEL Super Heroes](dm/games/01006F600FFC8000/README.md) | 1.0.1 | Experimental |
| [Luigi's Mansion 3](dm/games/0100DCA0064A6000/README.md) | 1.4.0 | Experimental |
| [Mario Golf: Super Rush](dm/games/0100C9C00E25C000/README.md) | 4.0.0 | Experimental |
| [Mario Kart 8 Deluxe](dm/games/0100152000022000/README.md) | 4.0.0, 4.0.1 | Experimental |
| [Metroid Dread](dm/games/010093801237C000/README.md) | 2.1.0 | Experimental |
| [Metroid Prime 4: Beyond](dm/games/010019A01E2F2000/README.md) | 1.1.0 | Experimental |
| [Minecraft Dungeons II](dm/games/0100A7C01B792000/README.md) | 1.1.3.0 | Experimental |
| [Monster Sanctuary](dm/games/0100A0F00DA68000/README.md) | 2.1.0 | Experimental |
| [My Time at Sandrock](dm/games/0100B63016916000/README.md) | 1.4.2.0 | Experimental |
| [New Pokémon Snap](dm/games/0100F4300BF2C000/README.md) | v0 | Experimental |
| [NieR:Automata The End of YoRHa Edition](dm/games/0100B8E016F76000/README.md) | 1.0.3 | Experimental |
| [OCTOPATH TRAVELER](dm/games/010057D006492000/README.md) | 1.0.5 | Experimental |
| [OCTOPATH TRAVELER 0](dm/games/01005270232F2000/README.md) | 1.0.5 | Experimental |
| [One Piece Pirate Warriors 4](dm/games/01008FE00E2F6000/README.md) | 1.0.0, 1.8.7 | Experimental |
| [Persona 5 Royal](dm/games/01005CA01580E000/README.md) | 1.0.2 | Experimental |
| [Pokémon Brilliant Diamond](dm/games/0100000011D90000/README.md) | 1.3.0 | Experimental |
| [Pokémon Legends: Arceus](dm/games/01001F5010DFA000/README.md) | 1.1.1 | Experimental |
| [Pokémon Legends: Z-A](dm/games/0100F43008C44000/README.md) | 2.0.2 | Experimental |
| [Pokémon Mystery Dungeon: Rescue Team DX](dm/games/01003D200BAA2000/README.md) | 1.0.0 | Experimental |
| [Pokémon Scarlet](dm/games/0100A3D008C5C000/README.md) | 1.0.0, 4.0.0 | Experimental |
| [Pokémon Shield](dm/games/01008DB008C2C000/README.md) | 1.3.2 | Experimental |
| [Pokémon Shining Pearl](dm/games/010018E011D92000/README.md) | 1.3.0 | Experimental |
| [Pokémon Sword](dm/games/0100ABF008968000/README.md) | 1.3.2 | Experimental |
| [Pokémon Violet](dm/games/01008F6008C5E000/README.md) | 1.0.0, 4.0.0 | Experimental |
| [Pokémon: Let's Go, Eevee!](dm/games/0100187003A36000/README.md) | 1.0.2 | Experimental |
| [Pokémon: Let's Go, Pikachu!](dm/games/010003F003A34000/README.md) | 1.0.2 | Experimental |
| [Prince of Persia: The Lost Crown](dm/games/0100210019428000/README.md) | 1.4.2 | Experimental |
| [Princess Peach: Showtime!](dm/games/01007A3009184000/README.md) | 1.0.0 | Experimental |
| [Resident Evil 4](dm/games/010099A00BC1E000/README.md) | v131072 | Experimental |
| [Sea of Stars](dm/games/01008C0016544000/README.md) | 2.0.59001, 1.0.45861, 3.0.60151 | Experimental |
| [SPY×ANYA Operation Memories](dm/games/010089B01AB44000/README.md) | 1.0.1 | Experimental |
| [STAR OCEAN THE SECOND STORY R](dm/games/010065301A2E0000/README.md) | 1.1.0 | Experimental |
| [STEINS;GATE RE:BOOT](dm/games/01008BC024FDE000/README.md) | 1.0.3, 1.0.4 | Experimental |
| [STORY OF SEASONS: Grand Bazaar](dm/games/0100DAE01E4C8000/README.md) | 1.5.0 | Experimental |
| [Stray](dm/games/010075101EF84000/README.md) | 1.0.0 | Experimental |
| [Super Mario 3D All-Stars](dm/games/010049900F546000/README.md) | 1.1.4 | Experimental |
| [Super Mario 3D World + Bowser's Fury](dm/games/010028600EBDA000/README.md) | 1.2.2 | Experimental |
| [Super Mario Bros. Wonder](dm/games/010015100B514000/README.md) | 1.0.0, 1.0.1, 1.2.1 | Experimental |
| [Super Mario Galaxy](dm/games/010099C022B96000/README.md) | 1.2.0, 1.3.1 | Experimental |
| [Super Mario Galaxy 2](dm/games/0100FD8022DAA000/README.md) | 1.2.0, 1.4.0 | Experimental |
| [Super Mario Odyssey](dm/games/0100000000010000/README.md) | 1.4.1 | Experimental |
| [Super Mario RPG](dm/games/0100BC0018138000/README.md) | 1.0.1 | Experimental |
| [Tetris Effect: Connected](dm/games/0100DE501433A000/README.md) | 2.0.2.2 | Experimental |
| [The Hundred Line -Last Defense Academy-](dm/games/010093C0215B4000/README.md) | 1.2.1 | Experimental |
| [The Legend of Zelda: Breath of the Wild](dm/games/01007EF00011E000/README.md) | 1.9.0, 1.6.0 | Experimental |
| [The Legend of Zelda: Echoes of Wisdom](dm/games/01008CF01BAAC000/README.md) | 1.1.0 | Experimental |
| [The Legend of Zelda: Link's Awakening](dm/games/01006BB00C6F0000/README.md) | 1.1.0 | Experimental |
| [The Legend of Zelda: Skyward Sword HD](dm/games/01002DA013484000/README.md) | 1.0.1 | Experimental |
| [The Legend of Zelda: Tears of the Kingdom](dm/games/0100F2C0115B6000/README.md) | 1.4.3 | Experimental |
| [The Witcher 3: Wild Hunt - Complete Edition](dm/games/01003D100E9C6000/README.md) | v458752 | Experimental |
| [Tomodachi Life: Living the Dream](dm/games/010051F0207B2000/README.md) | 1.0.4 | Experimental |
| [Trails in the Sky 1st Chapter](dm/games/01002C9022770000/README.md) | 1.0.7, 1.0.8 | Experimental |
| [Trails in the Sky 2nd Chapter](dm/games/01007A2027548000/README.md) | 1.0.3 | Experimental |
| [Unicorn Overlord](dm/games/010069401ADB8000/README.md) | 1.05 | Experimental |
| [Viewfinder](dm/games/0100F9D023176000/README.md) | 1.0.0 | Experimental |
| [WarioWare: Get It Together!](dm/games/0100563010E0C000/README.md) | 1.0.0 | Experimental |
| [Xenoblade Chronicles X: Definitive Edition](dm/games/0100453019AA8000/README.md) | 1.0.1, 1.0.2 | Experimental |
| [Yoru, Tomosu](dm/games/0100C2901153C000/README.md) | v0 | Experimental |
| [Yoshi's Crafted World](dm/games/01006000040C2000/README.md) | 1.0.1 | Experimental |

</details>

Open a game’s **⋯** menu to apply recommended settings for your phone when available.
Games use the phone’s language by default. You can override it for each game.

## What you need

- An Android 13+ phone with a Snapdragon (Adreno) GPU and at least 12 GB of RAM, 16 GB for Mario Kart World
  (`0400C3F00006E000`), 8 GB for Mewgenics (`04009B802881A000`) with RAM Saver on. Tested on a Snapdragon 8 Elite Gen 5 with 16 GB, with the phone's own Qualcomm (system) driver
  and Turnip.
- Your own dump from your console. Choose a [`.nx` archive](android/NX.md), a [`.nup` file](android/NUP.md) or a folder with `base/` and any `updates/<version>/` and `dlc/`, each with `exefs/` and `romfs/`.
- Recommended: a Windows PC or a Mac, and a phone cooler.

## Setup

Each game is prepared once into a **pack** (its code rewritten for Android, its shaders translated for Vulkan). A
computer does this much faster than the phone.

First install the APK from [Releases](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative/releases) and allow **All files access**.

**PC (Windows) or Mac** ([guide](docs/guides/pc-mac-packing.md)). Mac: tested. Windows: new and not yet tested on a
real PC - please report how it goes.

1. Download this repository and double-click `scripts\bananative.bat` (Windows) or `scripts/bananative.command`
   (Mac). The first time, it installs its tools (about 400 MB) into a folder you pick.
2. Pick the game (its folder, `.nx` or `.nup` file) and click **Prepare**.
3. Copy the game file or folder to the phone, and the pack next to it: `<title ID>-work/android-pack`.
4. In the app, tap **Add game** and pick the game file or folder. It finds the pack. (Or use **Import pack…** with the pack
   folder.)

**Phone only** ([guide](docs/guides/getting-started.md)): copy the game file or folder to the phone, tap **Add game**, then
**Prepare**. It runs in the background and can be paused; keep the phone on the charger. The first Prepare takes
about 20-45 minutes (mostly translating shaders). Prepare is incremental: later runs reuse existing shaders and
only rewrite code when its key changes (a few minutes). A computer is recommended for Mario Kart World (`0400C3F00006E000`).

## Second-screen companions

On a dual-screen handheld, you can follow live standings in Mario Kart World, find missing bananas and fossils in
Donkey Kong Bananza or check your inventory in Pokémon Pokopia while you play. Depending on the game, a companion
reads the running game, your latest save or both.

Find packages and supported game versions in [BananaNative-Companions](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative-Companions).
Compatibility with [Eden Duo Companions](https://github.com/igawa6/eden-duo-companions) is **best effort**.
Some packages, widgets and actions may be unavailable, even after a successful import.

Choose the game, open **Options → Game → More → Companions → Import ZIP** and select a `.dsmod.zip` that matches
your edition and build. The companion opens on the other built-in display the next time you play.
See [Companions](wiki/Settings-Game.md#companions) for setup and controls.

**Only install native companions you trust.** They run with the app’s permissions and can change files and saves.

## Problems

- Settings › **Readiness check** says what your phone is missing and fixes most items.
- A game's ⋯ button › **Share log** shares its log.
- Open an [issue](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative/issues/new/choose) with the form. More: [Troubleshooting](docs/guides/troubleshooting.md).

> [!IMPORTANT]
> Download Banana Native only from
> [git.eden-emu.dev](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative). Nobody
> from the project will ask you for money, keys or game files.

## Guides

[Getting started](docs/guides/getting-started.md) ·
[PC or Mac](docs/guides/pc-mac-packing.md) ·
[Storage access](docs/guides/storage-access.md) ·
[Saves](docs/guides/saves.md) ·
[Packs and app updates](docs/guides/packs-and-updates.md) ·
[GPU drivers](docs/guides/gpu-drivers.md) ·
[Troubleshooting](docs/guides/troubleshooting.md) ·
[Experimental games](docs/guides/experimental-games.md)

## More

[Features](docs/players/features.md) ·
[Performance](docs/players/performance.md) ·
[How it works](docs/players/how-it-works.md) ·
[About the project](docs/players/about.md) ·
[Videos and device reports](docs/players/videos.md) ·
[History](docs/players/history.md)

## Contributing

Each game's note says what is known and what is open ([games table](dm/games/README.md#games)); working on the code:
[docs/agents](docs/agents/README.md), [android/README.md](android/README.md). The experimental games need the
most help: see the issues marked
[help wanted](https://git.eden-emu.dev/Wick3dPhant0m/BananaNative/issues?state=open&labels=help+wanted).

## Contributors

Thank you to everyone whose pull requests are part of Banana Native:

<!-- contributors:start -->
[1982tito](https://git.eden-emu.dev/1982tito), [aidankinzett](https://git.eden-emu.dev/aidankinzett), [Amost-](https://github.com/Amost-), [blasteryui](https://git.eden-emu.dev/blasteryui), [casual-goon](https://git.eden-emu.dev/casual-goon), [Cer0-D](https://github.com/Cer0-D), [cr1stian](https://git.eden-emu.dev/cr1stian), [dopper](https://git.eden-emu.dev/dopper), [drew2388](https://git.eden-emu.dev/drew2388), [endSly](https://git.eden-emu.dev/endSly), [FrenklinFish](https://git.eden-emu.dev/FrenklinFish), [huahuahuahuahuahuahuahua](https://github.com/huahuahuahuahuahuahuahua), [iH8Ecchi](https://git.eden-emu.dev/iH8Ecchi), [inazuma2k8](https://git.eden-emu.dev/inazuma2k8), [ishtiaq156](https://github.com/ishtiaq156), [ligne12](https://github.com/ligne12), [loganrennick](https://git.eden-emu.dev/loganrennick), [lsmsmx](https://github.com/lsmsmx), [miol7s.h](https://git.eden-emu.dev/miol7s.h), [mleo2003](https://github.com/mleo2003), [MOHAMM3DX](https://git.eden-emu.dev/MOHAMM3DX), [nebadasSwifty](https://git.eden-emu.dev/nebadasSwifty), [nevercholt](https://git.eden-emu.dev/nevercholt), [Omnicrash](https://git.eden-emu.dev/Omnicrash), [P1R4N351](https://git.eden-emu.dev/P1R4N351), [parsifal295](https://github.com/parsifal295), [pyrodonkey](https://git.eden-emu.dev/pyrodonkey), [racerx](https://git.eden-emu.dev/racerx), [Raphix91](https://github.com/Raphix91), [sabogalc](https://git.eden-emu.dev/sabogalc), [ts-miller](https://git.eden-emu.dev/ts-miller), [v0lumehi](https://github.com/v0lumehi), [vscunha](https://git.eden-emu.dev/vscunha), [Wick3dPhant0m](https://git.eden-emu.dev/Wick3dPhant0m), [wraphs](https://git.eden-emu.dev/wraphs)
<!-- contributors:end -->

## Licence and credits

The Android app is **GPL-3.0-or-later** as a whole ([android/NOTICE.md](android/NOTICE.md)), because it includes frame
generation ported from [Eden](https://git.eden-emu.dev/eden-emu/eden) / [lsfg-vk](https://github.com/PancakeTAS/lsfg-vk)
and task and mesh shader lowering from [switch2mac](https://github.com/azmasm/switch2mac) /
[Eglantine](https://github.com/djihads80/eglantine). Each release is built from its tagged commit. nxnative's own files
keep their MIT licence ([LICENSE](LICENSE)); third-party code keeps its own ([dm/third_party](dm/third_party/README.md)),
and the shader translator built from it is GPL-3.0-or-later ([dm/third_party/ryujinx](dm/third_party/ryujinx/README.md)).
A few shader translator fixes are adapted from [nx2android](https://github.com/shirai91/nx2android) (MIT), credited in
[android/NOTICE.md](android/NOTICE.md).

Built on **[nxnative](https://github.com/seedds/nxnative)** by seedds (MIT) and everything it credits in its
[acknowledgements](docs/nxnative.md#acknowledgements), among them [d2r-mobile](https://github.com/jhaizhou-ops/d2r-mobile)
and [Ryujinx](https://github.com/Ryujinx/Ryujinx)'s shader translator. Mario Kart World (`0400C3F00006E000`) findings
from [kartnative](https://github.com/pahorema/kartnative) (pahorema) and switch2mac (azmasm). Thanks to all of them and
to everyone who reported issues or sent pull requests.

Only use games you own. Don't ask for games, keys or dumps.

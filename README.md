# psb-editor

Qt6/OpenGL editor for LEGO Universe ForkParticle .psb particle effects.

Part of the [LU-Rebuilt](https://github.com/LU-Rebuilt) project.

![A cartoon fire in the PSB editor, with its settings](docs/images/psb-editor.png)

## Usage

```
psb_editor [file.psb|file.txt|file.peb|file.pkg]
```

| File | What it is |
|------|------------|
| `.psb` | One emitter, as the game loads it |
| `.txt` | An effect: several emitters with their places and settings |
| `.peb` | A Particle Studio project: what the artists worked on |
| `.pkg` | A project packed with its textures and models |

All four can be edited and saved. An unedited file comes out byte for byte. Saving an effect also saves the `.psb` files that were changed; saving it in another folder writes all of them there. Projects of version 114 can only be read.

In a project you can change the settings, textures, animation keys and position of each emitter. Adding, removing, renaming and hiding emitters, the points of a path and Particle Studio's scene settings are not possible yet; they are kept as they are. [Working on the PSB editor](docs/developing.md#what-is-missing) has the full list.

**Projects and packages:**
- *File > Export Game Files* writes the `.txt` and `.psb` files the game needs. Many projects differ from the game's `.psb` files, so exporting one can undo later changes; to change an effect as it is in the game, edit its `.psb` or `.txt`. Emitters hidden in the project are left out. A project does not hold FACING, LOOP, TRAIL, DIST and the other effect settings, so the `.txt` starts with the game's defaults.
- *File > Extract Package* writes the project, models and textures of a `.pkg` as separate files.
- *Playback > Show Hidden Emitters* also plays the emitters that are switched off.
- The preview uses a package's own textures. It does not show the `.x` models.

### Features

**Simulation:** lu-assets' `psb_simulator`, written from the 1.10.64 client's code. Its [README](https://github.com/LU-Rebuilt/lu-assets/blob/main/src/forkparticle/psb/README.md#simulation-details) has the details.
- The client's fixed step and its order of spawning, ageing and moving. LU runs a 1/120 s step for every 1/60 s that passes, so effects play at half the pace their files give
- All 13 emission volumes, and particles that follow a path curve
- Animation tracks, including what happens when one ends with or without LOOP
- Drag, point forces and gravity; spin; size and color phases; flipbook textures
- Burst and pre-start are ignored, as in the client

- Child emitters: each particle of a file with a reference asset carries its own copy of that emitter
- Fading by distance (DIST and DMIN) in effects

**Rendering:**
- Sprites placed as the client does it: all 10 particle modes, rectangle and diamond shapes, RSX mirroring
- Blending as LU draws it: *EBLENDMODE picks one of five render batches (sub_01092380 / sub_010c7a80): 1 = ONE/ONE, 6 = SRCALPHA/ONE, 4 = alpha blend with alpha test and depth write, others = alpha blend
- Textured sprites with DDS texture loading (DXT1/3/5 software decode)
- Sprite atlas UV rect support for texture page sub-regions
- TRAIL: particles stay behind when the emitter moves
- Distance culling (DIST/DMIN from effect file)
- Distance sorting (DS flag: back-to-front particle order)
- Sprite width, height and rotation from *SCALE and *ROTATION

**Effect file support:**
- All tags: EMITTERNAME, TRANSFORM, FACING, ROT, TRAIL, TIME, DS, SE, MT, DIST, DMIN, PRIO, LOOP
- Per-emitter texture editing (Ctrl+T with emitter selection)
- Auto-frame camera to fit all emitters on load

**Editor:**
- Property tree with all PSB fields using official ForkParticle names from MediaFX RE
- Decoded particle mode: which way the sprites face
- Flag annotations (path following, spin direction overrides)
- Point forces: position, strength, radius, repel/attract/turbulence
- Shown, but not editable: child emitters (reference assets), custom data chunks and the path curve
- Animation track: fps, flags (which fields are interpolated), and every key's frame and emitter values, all editable; add/remove keys
- Saving an unedited file reproduces it byte for byte; adding or removing textures or keys lays the file out again in MediaFX's order
- Color swatches with color picker (double-click)
- Undo/redo for all edits, and a question before unsaved changes are lost
- Emitter motion preview (orbit + bob) to test ROT/MT/Trail flags

### Camera Controls

| Input | Action |
|-------|--------|
| Left drag | Orbit |
| Middle drag | Pan |
| Right drag | Zoom |
| Scroll wheel | Zoom (proportional) |

### Keyboard Shortcuts

| Key | Action |
|-----|--------|
| Ctrl+O | Open PSB/Effect file |
| Ctrl+S | Save |
| Ctrl+Shift+S | Save As |
| Ctrl+T | Edit Textures |
| Ctrl+R | Restart (preserves camera) |
| Space | Play/Pause |
| Ctrl+Z | Undo |
| Ctrl+Shift+Z | Redo |

### Toolbar

- **Speed** — Playback speed multiplier (0.1x - 10x)
- **Emission** — Emission rate multiplier (0.1x - 20x)
- **Force Loop** — Restart emitters when their animation track ends, even without LOOP. Off, an emitter without LOOP disappears then, as in the game
- **Grid** — Show/hide ground grid and axes
- **Emitter Motion** — Preview particles on a moving emitter (orbit + bob)

**Setup:** Set the client root to the game's install directory (containing `res/`) so the editor can find texture pages in `res/forkp/textures/dds/`. Auto-detected when opening files from within a client directory.

## Building

```bash
cmake -B build
cmake --build build -j$(nproc)
```

Requires CMake 3.25, a C++20 compiler, Qt6 (Widgets, OpenGLWidgets) and OpenGL. CMake downloads the other libraries.

To change the program, read [Working on the PSB editor](docs/developing.md): how it is built up, how to test it, and what is missing.

## Acknowledgments

Reverse-engineered from:
- **legouniverse.exe** — Complete particle simulation pipeline
- **mediafx.exe** — Official ForkParticle field names and UI labels

## License and credit

Copyright (C) 2026 [the LU-Rebuilt contributors](https://github.com/LU-Rebuilt). Free software under the [GNU Affero General Public License, version 3](LICENSE): use it, change it and pass it on, but keep the copyright line and the license, say what you changed, and offer the source code, also to people who only use it over a network. What you make with it is yours; the license is about the program, not about your mods.

You do not have to name us anywhere else. If you would like to:

> Made with [LU PSB Editor](https://github.com/LU-Rebuilt/psb-editor) by the LU-Rebuilt contributors

The libraries in it have licenses of their own: [THIRD_PARTY_NOTICES](THIRD_PARTY_NOTICES).

LEGO and LEGO Universe are trademarks of the LEGO Group. This project is not affiliated with or endorsed by the LEGO Group, NetDevil or Gazillion Entertainment. The game's own files are not covered by this license.

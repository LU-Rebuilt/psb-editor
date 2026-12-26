# Working on the PSB editor

What to know before changing the program: how it is built up, how to test it, what it cannot do yet, and what to watch out for.

## Where things are

The editor has the windows. Reading, writing and simulating are in [lu-assets](https://github.com/LU-Rebuilt/lu-assets/tree/main/src/forkparticle), so that other tools can use them too. A change to a file format belongs there, not here.

| File | What it does |
|------|--------------|
| `src/document.h/.cpp` | The open file and everything that belongs to it: open, save, export, extract. No user interface |
| `src/main_window.h/.cpp` | Menus, the property tree, undo |
| `src/particle_gl_widget.h/.cpp` | The preview: runs lu-assets' `psb_simulator` and draws the particles |
| `src/texture_editor.h/.cpp` | The window for the texture list and its rectangles |
| `tests/document_tests.cpp` | Tests of the document and of undo in the window |

The formats, each with its own page:

| Format | Page |
|--------|------|
| `.psb`: every byte, the flags, and how the client plays it | [psb](https://github.com/LU-Rebuilt/lu-assets/blob/main/src/forkparticle/psb/README.md) |
| `.peb`: Particle Studio projects | [peb](https://github.com/LU-Rebuilt/lu-assets/blob/main/src/forkparticle/peb/README.md) |
| `.txt`: effects | [effect](https://github.com/LU-Rebuilt/lu-assets/blob/main/src/forkparticle/effect/README.md) |
| `.pkg`: packed projects | [pkg](https://github.com/LU-Rebuilt/lu-assets/blob/main/src/forkparticle/pkg/README.md) |

The Light/Dark menu and other shared window code come from [tool-common](https://github.com/LU-Rebuilt/tool-common).

## Building and testing

```bash
cmake -B build -DPSB_EDITOR_BUILD_TESTS=ON
cmake --build build --parallel 4
ctest --test-dir build --output-on-failure
```

The tests make their own files; they need neither the game nor a screen.

CMake downloads lu-assets and tool-common from their `main` branches. To work on them at the same time, point it at your own copies:

```bash
cmake -B build -DPSB_EDITOR_BUILD_TESTS=ON \
      -DFETCHCONTENT_SOURCE_DIR_LU_ASSETS=/path/to/lu-assets \
      -DFETCHCONTENT_SOURCE_DIR_TOOL_COMMON=/path/to/tool-common
```

A change that needs new lu-assets code only builds on GitHub once that code is on lu-assets' `main`.

GitHub builds and tests every pull request to `main`, and every push to a branch called `ci/<anything>`. Commit messages follow [CONTRIBUTING](../CONTRIBUTING.md).

## How a file is held

`Document` has one `EmitterDoc` for every emitter, whatever kind of file is open.

| Open file | `emitters[i]` | `effect.emitters[i]` | `project.emitters[i]` |
|-----------|---------------|----------------------|-----------------------|
| `.psb` | the one emitter | - | - |
| `.txt` | the `.psb` of that name | the lines of the effect | - |
| `.peb`, `.pkg` | the emitter's settings | its name and transform | the project's own record |

- **The lists line up by position.** Whatever adds, removes or moves an emitter has to do it in all of them.
- **In an effect, two entries can share one `EmitterDoc`,** when they name the same `.psb`. An edit then shows in both.
- **In a project, edits stay in `emitters` and `effect` until saving.** `editedProject()` in `document.cpp` puts them into a copy of `project`. What the editor does not show is written back as it was read.
- **`layoutDirty`** means that keys were added or removed, **`texturesDirty`** that the texture lists changed. Saving then lays the file out again. Without them every byte stays where it was, which is why an unedited file comes out identical. Set the flag when you change the length of a list.

### Fields in the tree

`buildInfoTree()` lists the settings that emitters and animation keys share, `buildPsbTree()` the rest. A new field is one line, such as `addFloat(section, "Name", p.field)`.

A field is kept as its owner plus an offset (`FieldBinding`), not as a pointer, because adding a key moves the keys in memory. Before adding fields of another structure, set `fieldBase_` to a function that finds that structure again.

### Undo

Every edit goes through the undo stack:

| Command | For |
|---------|-----|
| `EditFieldCommand` | one value |
| `EditEmitterCommand` | an emitter's lists: textures and keys. It keeps the emitter as it was before and after |
| `EmitterListCommand` | adding an emitter at the end of an effect, or removing the last one |

The document counts as saved when the undo stack is at its clean mark. An edit that goes around the stack can be lost without a question.

## What is missing

**Projects (`.peb`, `.pkg`)**
- Emitters cannot be added, removed, renamed, put in another order, or hidden and shown for good.
- The points of a path cannot be edited. The tree shows only their number and the path's length.
- The scene (camera, lights, models, canvas, timeline, render output) is kept, but not shown.
- Version 114 can be opened, but not saved. Only three such files are known.

**Effects (`.txt`)**
- An emitter can be added only at the end, and only the last one can be removed.

**All files**
- Point forces can be edited, but not added or removed.
- Child emitters, custom data chunks and the path curve are only shown.
- An emitter's position can be edited, its rotation in the transform cannot.
- There is no *New*: start from a copy of an existing file.
- The preview does not draw a package's `.x` models.

**Not checked**
- No file from this editor has been tried in the game, and no saved project in Particle Studio.
- The preview follows the client's code, but has not been compared with the game side by side.

## Adding emitter functions to projects

Adding, removing, renaming and hiding emitters is the most useful next step. What it touches:

1. **All three lists**, see above. `EmitterListCommand` only knows two of them, and only the end of the list. Undo has to bring back the project's own record (`PebEmitter`) too, with its editor settings, force slots, path points and parent.
2. **`editedProject()`** goes through `project.emitters` and takes the edits at the same position. It needs no change as long as the lists line up.
3. **Names.** `PebEmitter::name_raw` has 32 bytes with the ending NUL, so 31 characters. The name becomes the name of the `.psb`: no slashes, and no two emitters with names that differ only in case. `exportGameFiles()` refuses such projects.
4. **References by name.** `parent_raw` holds the name of the parent, or `NULL`. A child emitter is found through the key of a reference asset (`psb.ref_assets`). Renaming or removing an emitter has to follow both.
5. **Hiding** is `editor_settings.hidden`, with `EmitterDoc::hidden` as the copy that the preview and the tree use. `editedProject()` does not write it back yet.
6. **The emitter count** needs no care: `peb_write` counts.

In a new emitter, take over the settings of an existing one. `PebEditorSettings` holds the range of every slider in Particle Studio, and zeros there would leave its sliders without a range.

For the tests, `test_project()` has a small project to start from.

## Watch out for

- **Exporting an old project can undo later work.** For more than half of the game's emitters that can be compared, the project and the `.psb` beside it differ in some setting. To change an effect as it is in the game, edit its `.psb` or `.txt`.
- **A project has no FACING, LOOP, TRAIL, DIST and so on.** An export starts them at the game's defaults.
- **The bounding box is not measured again.** Particle Studio does that while exporting; we keep the old one.
- **Path points are not the path.** In a CONE path they are the control points of a curve, and the `.psb` has samples of that curve. The project keeps the control points, so `editedProject()` drops `path_curve`.
- **Projects can hold private data** of the artist's computer after the background path. Saving keeps it.
- **Effects play at half the pace of their numbers.** That is how the client does it, not a mistake in the preview.
- **Burst and pre-start do nothing,** as in the client.

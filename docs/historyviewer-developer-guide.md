# Historyviewer developer guide

How the viewer is built, how it works inside, and where to change things. How to use it is in the [user guide](historyviewer-user-guide.md).

## Principles

- It must run on Windows XP and on the hardware of that time: C++98, the Win32 API and OpenGL 1.1. Newer OpenGL features (vertex buffers, texture compression, anisotropic filtering, vertical sync) are used only if the graphics card has them.
- No libraries other than Windows' own: gdi32, user32, kernel32, opengl32 and winmm. If one is ever needed, it should be open source and from the same period.
- Historyviewer adapts to the output of wallroofer, roader and landcoverer, not the other way round. Differences are handled in the converter.
- Everything that a player may want to change is in a settings file, not in the code.

## Building

**Code::Blocks 10.05:** open `Historyviewer\Historyviewer.cbp` and build the Release target. The program goes to `Historyviewer\bin\Release`. The project file already has the libraries and the option `-std=c++98`. New source files must be added to the project.

**MinGW from the command line**, in the `Historyviewer` folder:

```
windres Historyviewer.rc resources.o
g++ -std=c++98 -O2 -static -mwindows resources.o car.cpp common.cpp main.cpp models.cpp settings.cpp vegetation.cpp xp_compat.cpp -o bin\Release\Historyviewer.exe -lgdi32 -luser32 -lkernel32 -lopengl32 -lwinmm
```

Use a 32-bit MinGW for a program that runs on 32-bit Windows. `main_old.cpp` is not part of the program.

**Newer compilers and Windows XP:** newer MinGW libraries use functions that came after Windows XP (such as `GetThreadId`), and XP then refuses to start the program. `xp_compat.cpp` replaces them, so keep it in the build. To see what a finished program needs from Windows, run `objdump -p Historyviewer.exe` and look at the names under `DLL Name`.

## Source files

| File | Contents |
|---|---|
| `main.cpp` | Windows, input, cameras, terrain and ground, tile loading, the text overlay, the menu and the start window |
| `models.cpp` | Buildings and roads: `models::Layer` reads and draws both |
| `vegetation.cpp` | Plants as billboards |
| `xp_compat.cpp` | Replacements for functions that Windows XP lacks, only for newer compilers |
| `car.cpp` | The car: driving, its camera, its model and the ground under it |
| `settings.cpp` | Graphics presets, `settings.ini` and the rows of the menu |
| `common.cpp` | File reading, textures, vertex buffers, visibility tests |
| `Historyviewer.rc` | The icon and `program.ini` that are built into the program |

## How it works

**Coordinates.** X is east, Y up and Z south, in metres from the origin in `terrain_index.txt`. Positions are drawn relative to the camera, because map coordinates are too large for the 32-bit floats of the graphics card. Compass angles (`yaw`) grow clockwise from north.

**Tiles.** Every terrain tile may have a building, road, ground and vegetation file. The main thread chooses the nearest tile that is missing or has the wrong level of detail (`updateStreaming`) and asks the loader thread for it (`loaderMain`). The loader only reads files into memory. **OpenGL may be used only on the main thread**, so uploading to the graphics card happens there. The lists between the threads are protected by `loaderLock`. When the cache is full, the farthest tiles are dropped first.

**Drawing order** (`render`): sky, terrain, roads, car, buildings, plants, overlay and menu.

**Depth.** The nearest drawn distance grows as the camera rises (`nearestDistance`). A depth buffer is accurate far away only if nothing very close is drawn; with a fixed limit of 1 m, roads and ground flickered from high up. The terrain is also moved slightly away in depth and small parts slightly closer (`glPolygonOffset`).

**The car.** The four wheels follow the ground: `groundHeight` finds the first surface below a point, looking from 1.5 m above it, so the car can be both on a bridge and under it. The drawn meshes are in graphics memory and can't be read back, so the loader thread reads the ground near the car separately (`loadDriveGround`, `car::Ground`). Water, wires, poles and similar are left out by the names of their materials (`notGround` in `models.cpp`).

**The mouse** is captured by hiding it, keeping it in the window and moving it back to the middle after every movement (`captureMouse`). Call `showMessage` instead of `MessageBox` while the viewer runs, so that it is released first.

## Settings files

All are `.ini` files read with the Windows functions for them.

| File | Place | Made by |
|---|---|---|
| `car.ini` | Next to the program | The program, if it is missing |
| `settings.ini` | Next to the program, or `%APPDATA%\Historyviewer settings.ini` if that can't be written | "Save settings to file" |
| `program.ini` | Next to the program or in one of the three folders above it | In the repository, edited by hand. It is also built into the program and used when no file is found. For another icon in the `.exe`, change its name in `Historyviewer.rc` too |

**A new graphics setting:** add it to the `enum` in `settings.h` and, at the same place, a row to `items` in `settings.cpp`. The row has its name in the menu, its name in the file, the limits, the step and the value for each preset. The menu and the file then handle it. Take it into use in `applyViewerSettings` in `main.cpp`.

**Changing a preset:** edit the last numbers of the rows in `items` (Very low, Low, Medium, High, Ultra).

**A new car value:** add it to the `enum` and to `SETTINGS` in `car.cpp`, and use it as `settings[NAME]`. The comment in the row is written to `car.ini`. A `car.ini` made earlier gets the new line without the comment.

## City data

`convert_wallroofer_tiles.py` makes the data folder. The older scripts described in the README make the same kinds of files in separate folders. All numbers are little-endian, and the text files list one tile or material after another.

| File | Contents |
|---|---|
| `terrain_index.txt` | `TERRAIN_INDEX_V2`, the origin, and the file and bounds of every tile |
| `terrain\*.trn` | `TRN2`: the exact mesh, then height grids at 2.5, 5, 10 and 25 m. `TRN1` has only grids |
| `buildings\*.bld`, `roads\*.rod` | `BLD2` and `ROAD1`: triangles grouped by material |
| `ground\*.lcm` | `LCM1`: the number of the ground texture in each cell, first row in the south |
| `plants\*.veg` | `VEG1`: the places of the plants |
| `car\vasa.car` | `CAR1`: the body and four wheels, with colours for each vertex |
| `*_index.txt`, `*_materials.txt`, `assets.txt` | Which files and textures belong together |
| `textures\` | Uncompressed 32-bit TGA, first row at the bottom, sides powers of two |

The height grids stay 0.15 m below roads and water, so that they don't come through them. Groups of category 100 are small parts, which are drawn only near the camera.

Useful options of the converter: `--tiles=-8_8,-8_9` converts only some tiles, `--roader`, `--landcoverer` and `--wallroofer` give other tile folders, and `--texture-size` and `--plant-size` change the size of the pictures. The car's size, and how much its small shapes are simplified, are the `CAR_` values at the beginning of the script.

## Testing a change

Convert a few tiles to a folder of their own, drop it on the program and check at least the presets Very low and Ultra:

`python convert_wallroofer_tiles.py C:\path\to\tapio-ota-viewer Historyviewer\tapiola2000_test --tiles=-8_8,-8_9,-7_8,-7_9`

The overlay (F1) shows the frame rate, the memory in use and the number of files that could not be read. "Load errors" should be 0.

Known limits: ground textures have hard edges where they meet, scanned models are replaced by simple ones, and dense tiles fill the cache of the lower presets before the view distance is reached. The to-do list is in [issues-plans.md](../issues-plans.md).

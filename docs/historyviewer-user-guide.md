# Historyviewer user guide

Historyviewer shows a historical city model that you can fly and drive around in. It is a small Windows program made for old computers: it needs OpenGL 1.1 and is built for 32-bit Windows XP and later. It has not been tried on a real XP computer yet.

If you want to change the program itself, see the [developer guide](historyviewer-developer-guide.md).

## Starting

1. Start `Historyviewer.exe` (in `Historyviewer\bin\Release`).
2. Choose a graphics preset. On an old computer start with **Low** or **Very low**. You can also choose full screen and its resolution here.
3. You start in the air over the middle of the city. The tiles nearest to you load first.

The program finds the city data by itself, if the data folder is next to the program or in one of the three folders above it. To open another data folder, drop the folder on `Historyviewer.exe`.

## Controls

The mouse always turns the view, so you don't need to hold a button. Open the settings with Esc to get the mouse pointer back. Switching to another program with Alt+Tab frees it too.

| Key | What it does |
|---|---|
| W, A, S, D | Move |
| Q, E | Down, up |
| Shift | Move four times faster |
| Mouse wheel | Flight: speed. Orbit: zoom. Car: distance to the car |
| Tab | Change between flight and orbit |
| Right button + mouse | Orbit: move sideways |
| C | Get in the car, or out of it |
| Esc | Open and close the settings |
| Home | Close the program |
| F1 | Hide or show the help text |
| F2 | Wireframe |
| F3, F4, F6 | Hide or show plants, buildings, roads |
| F5 | Go to the first tile that has buildings |

In orbit mode the camera turns around the orange cross.

## Driving

C puts the car on the ground below you (in orbit mode at the orange cross) and gets you in. W accelerates, S brakes and then reverses, A and D steer. C gets you out, and the camera stays where it is. There is no suspension and there are no collisions, so you can drive through walls.

If C does nothing, the data folder has no car. [Adding the city data](#adding-the-city-data) tells how to add it.

### Changing how the car drives

The program makes `car.ini` next to `Historyviewer.exe` the first time it starts. Open it in Notepad, change a number and save. The file is read every time you get in, so press C twice to try the change.

| Name | Usual value | Meaning |
|---|---|---|
| `max_speed_kmh` | 120 | Top speed, km/h |
| `max_reverse_kmh` | 20 | Top speed in reverse, km/h |
| `acceleration` | 3.0 | From standstill, m/s². It fades towards the top speed. 3.0 gives 0–100 km/h in about 13 s |
| `braking` | 8.0 | m/s² |
| `coasting` | 0.8 | Slowing down with no key pressed, m/s² |
| `max_steer_degrees` | 35 | Largest angle of the front wheels, the same at every speed |
| `steer_rate` | 70 | How fast the front wheels turn when the car stands still, degrees per second |
| `steer_half_speed_kmh` | 40 | The wheels turn slower the faster you drive: half as fast at this speed. They straighten equally fast at every speed |
| `mouse_sensitivity` | 0.003 | Turning of the camera in the car, radians per pixel |
| `camera_distance` | 7.0 | Distance from the car when you get in, m |
| `min_distance`, `max_distance` | 3.0, 60.0 | Limits of the mouse wheel, m |

If the steering is too quick at speed, lower `steer_half_speed_kmh`. If it is too slow, raise it. Delete the file to get the usual values back.

## Graphics settings

Esc opens the settings. Up and Down select a row, Left and Right change it, and the mouse works too: left button for more, right button for less. You can keep moving with WASD, Q and E while the settings are open, to see what a change does. Rows marked "at the next start" change only when the program starts again.

| Setting | If the program is slow |
|---|---|
| View distance | The most useful one to lower. Load radius and Unload radius follow it upwards |
| Cache | Memory for the city. If it fills up, the far tiles are missing. Raise it if you have memory, lower it if Windows starts to use the hard disk |
| Buildings, Roads, Vegetation up to | Part of the view distance where they are drawn |
| Small parts up to | Window frames, drainpipes, road markings and so on. Lower it |
| Terrain detail | Lower it |
| Vegetation cards, LOD floor, density | Fewer cards, a higher floor and a larger N are faster |
| Texture size, compression | Smaller and compressed textures need less graphics memory |
| Texture filter | "simple" is the fastest |
| Lighting, Fog, Sky, Ground | Small effect on newer cards, larger on very old ones |
| Frame rate limit, Vertical sync | Turning both off shows how fast the computer is |

### Saving your own settings

Changes are **not** saved by themselves. Choose "Save settings to file" in the settings. That makes `settings.ini` next to the program, and the start window then has the button "Custom settings", which uses it. "Load settings from file" takes the saved settings back into use while the program runs.

`settings.ini` is plain text. The line above every value tells what can be written there. Delete the file to get rid of the saved settings. If the program's folder can't be written to, for example on a CD, the file goes to your application data folder (`%APPDATA%\Historyviewer settings.ini`).

## Adding the city data

The data is made from the tiles of wallroofer, roader and landcoverer, the same ones that the Godot viewer tapio-ota-viewer uses. You need Python 3 and `pip install numpy scipy pillow`. In the main folder of this repository, run:

`python convert_wallroofer_tiles.py C:\path\to\tapio-ota-viewer`

The result goes to `Historyviewer\tapiola2000`, where the program finds it. To only add the car to data that was converted earlier, add `--car-only` to the command.

## Name and logo

The name in the title bar and the logo are built into the program, so the `.exe` works alone in any folder. To change them, put a file `program.ini` next to the program:

```
[Program]
name = Tapiola 2000
logo = logo\tapiola2000.ico
```

The program looks for the file next to itself and in the three folders above it. The place of the logo is relative to `program.ini`, and the logo is an icon file. `python make_logo_icon.py picture.png` makes one from a picture.

## Problems

- **"Cannot read terrain_index.txt":** the data folder was not found. Put it in the `Historyviewer` folder or drop it on the program.
- **Parts of the city are missing far away:** the cache is full. Raise "Cache", or lower "View distance".
- **The city looks grey far away:** that is fog, which hides the edge of the view. It can be turned off.

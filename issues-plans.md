# Historyviewer issues and plans

Updated 2026-12-30 16:40 (Helsinki time)

This is the to-do list for Historyviewer. Older notes for the whole repo are in plans.md.

- **Issues** get fixed when work is being done on Historyviewer anyway.
- **Plans** are started only on a specific command. Threads are free to ask whether a plan should be done.

## Issues

| # | Issue | Status |
|---|---|---|
| H1 | Capture the mouse at start, release it in the Esc menu | Fixed 2026-12-30 (branch pr-9-controls-and-settings) |
| H2 | WASD and Q/E keep working while the Esc menu is open (camera and car) | Fixed 2026-12-30 (branch pr-9-controls-and-settings) |
| H3 | Settings panel should be slightly transparent | Fixed 2026-12-30 (branch pr-9-controls-and-settings) |
| H4 | Rename "Exit to Windows: button" to use Home, and make Home close the program | Fixed 2026-12-30 (branch pr-9-controls-and-settings) |
| H5 | Save settings to a file, load them, and add a "Custom settings" preset to the launcher | Fixed 2026-12-30 (branch pr-9-controls-and-settings) |
| H6 | Remove the world view and its Home keybind | Fixed 2026-12-30 (branch pr-9-controls-and-settings) |
| H7 | Flickering (z-fighting) when zoomed far out | Fixed 2026-12-30 (branch pr-10-depth-precision) |
| H8 | Use the Tapiola 2000 logo, and title the window "Historyviewer - Tapiola 2000" | Fixed 2026-12-30 (branch pr-9-controls-and-settings) |
| H9 | Car settings in an editable file | Fixed 2026-12-30 (branch pr-8-car-settings) |
| H10 | Car steering must not get weaker at speed (also in Godot) | Fixed 2026-12-30 (branches pr-8-car-settings and pr-12-steering-and-icon); Godot: branch car-full-steering in tapio-ota-viewer |

## Plans

| # | Plan | Status |
|---|---|---|
| HP1 | Street lights, when street lights are implemented in roader | Waits for roader |

## Issue details

### H1: Mouse capture
The mouse should be captured when the program starts, so that the camera can be moved without holding the left or right mouse button. Opening the Esc menu releases the mouse.

### H2: Movement keys in the Esc menu
While the Esc menu is open, the WASD controls of both the car and the camera should work, Q and E too. There should be no other camera controls (the mouse does not turn the camera).

### H3: Transparent settings panel
The settings panel should have a slightly transparent background.

### H4: Exit with Home
In the Esc menu, change the "button" part of "Exit to windows: button" to "Home", and make the Home key close the program and exit to Windows. Home is free once H6 is done.

### H5: Saved custom settings
Add an Esc menu entry "Save settings to file", which saves the settings to a file (for example settings.file, in whatever file type suits best), and an option to load them from the file. Add a new preset "Custom settings" to the launcher, which loads the settings from that file. Custom settings are NOT saved automatically when the program closes, only when the user chooses to save. By default the file doesn't exist, and the launcher shows something like "no settings file found" in its slot.

### H6: Remove the world view
The world view and its Home keybind are removed.

### H7: Flickering when zoomed far out
When zoomed very far, the world flickers and z-fights; closer in it can't be noticed. It is not known whether this is expected. Claude's guess, not checked in the code: the depth buffer loses precision at long range, so roads and ground that are close in height fight each other. Moving the near plane out as the camera zooms out, or a depth offset for roads, would be the first things to try.
Screenshot: H_historyviewer_zfight.png in the project files (generator-issues).

### H8: Logo and title
Historyviewer should use the same Tapiola 2000 logo as the Godot project. The title bar should read "Historyviewer - Tapiola 2000". "Tapiola 2000" must come from a field that defines the program name, not from a hardcoded value.

### H9: Editable car settings
The car's parameters should be in an editable file, for example the maximum steering angle and acceleration: the same things that are editable in Godot.

### H10: Steering at speed
In both Godot and Historyviewer, the maximum steering angle must not get smaller as the speed rises. Now it is annoying to drive fast, because the car arbitrarily doesn't steer properly.

Refined by Samuli the same day: the full angle must be reachable at speed too, but the wheels should turn towards it slower than at low speed.

## Plan details

### HP1: Street lights
Historyviewer should get street lights when they are implemented in roader (plan P2 in the wallroofer repository's issues-plans.md).

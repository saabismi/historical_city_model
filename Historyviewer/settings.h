#ifndef SETTINGS_H_INCLUDED
#define SETTINGS_H_INCLUDED

#include "common.h"

#include <string>
#include <vector>

// Graphics settings: the presets, the values in use and the settings file.

namespace settings {

// In the order of the settings menu.
enum {
    PRESET,
    VIEW_DISTANCE,
    LOAD_DISTANCE,
    UNLOAD_DISTANCE,
    CACHE,
    BUILDING_DISTANCE,
    ROAD_DISTANCE,
    DETAIL_DISTANCE,
    PLANT_DISTANCE,
    TERRAIN_DETAIL,
    GROUND,
    LIGHTING,
    PLANT_CARDS,
    PLANT_LOD,
    PLANT_DENSITY,
    TEXTURE_SIZE,
    TEXTURE_COMPRESSION,
    TEXTURE_FILTER,
    FOG,
    SKY,
    FRAME_LIMIT,
    VERTICAL_SYNC,
    LOADING,
    FULL_SCREEN,
    RESOLUTION,
    SAVE, // These rows are buttons.
    LOAD,
    EXIT,
    COUNT
};

const int PRESET_COUNT = 5;

extern int values[COUNT];

const char* presetName(int preset);

// Set every quality setting. Screen and speed settings stay as they are.
void usePreset(int preset);

// Change one setting a step up (1) or down (-1).
void change(int index, int direction);

// Raise the loading distances so that they cover the view distance.
void fixDistances();

const char* label(int index);
std::string valueText(int index);

// Screen and speed settings of a computer where nothing has been saved.
void useDefaults();

// settings.ini next to the program. It is written only when the user asks for
// it. load() returns false and changes nothing if there is no file.
bool fileFound();
bool load();
bool save();

// Call after the start, so that the menu can tell which changes are waiting
// for the next one.
void rememberStart();

struct DisplayMode {
    int width;
    int height;
    int bits;
};

// Screen modes of the computer. RESOLUTION is an index into this list.
const std::vector<DisplayMode>& displayModes();

} // namespace settings

#endif

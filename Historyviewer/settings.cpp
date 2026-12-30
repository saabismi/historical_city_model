#include "settings.h"

#include <algorithm>
#include <cstdio>
#include <fstream>

namespace settings {

static const char* const OFF_ON[] = { "off", "on" };
static const char* const DETAILS[] = { "full", "half", "quarter", "lowest" };
static const char* const GROUNDS[] = { "plain colour", "textures" };
static const char* const FILTERS[] = {
    "simple", "smooth", "sharp", "sharpest"
};
static const char* const LIMITS[] = { "off", "30 FPS", "60 FPS" };
static const char* const LOADINGS[] = { "gentle", "normal" };

static const char* const PRESETS[PRESET_COUNT + 1] = {
    "Very low", "Low", "Medium", "High", "Ultra", "custom"
};

struct Item {
    const char* label;
    const char* key;          // Name in the settings file.
    int minimum;
    int maximum;
    int step;                 // 0 for distances, see change().
    const char* unit;
    const char* const* names; // Texts shown instead of the numbers.
    bool nextStart;           // A change takes effect at the next start.
    bool quality;             // Set by the presets.
    int presets[PRESET_COUNT];
};

// Settings outside the presets have the same starting value in each column.
static const Item items[COUNT] = {
    {"Preset", 0, 0, PRESET_COUNT, 1, "", PRESETS, false, false,
        {0, 0, 0, 0, 0}},
    {"View distance", "view_distance", 200, 20000, 0, " m", 0, false, true,
        {400, 800, 1200, 10000, 20000}},
    {"Load radius", "load_radius", 200, 20000, 0, " m", 0, false, true,
        {400, 800, 1200, 10000, 20000}},
    {"Unload radius", "unload_radius", 300, 25000, 0, " m", 0, false, true,
        {600, 1100, 1500, 15000, 25000}},
    {"Cache", "cache_mb", 32, 512, 16, " MB", 0, false, true,
        {32, 48, 96, 192, 512}},
    {"Buildings up to", "building_distance", 25, 100, 25,
        "% of view distance", 0, false, true, {100, 100, 100, 100, 100}},
    {"Roads up to", "road_distance", 25, 100, 25,
        "% of view distance", 0, false, true, {100, 100, 100, 100, 100}},
    {"Small parts up to", "detail_distance", 0, 2000, 50, " m", 0,
        false, true, {100, 200, 300, 600, 2000}},
    {"Vegetation up to", "vegetation_distance", 25, 100, 25,
        "% of view distance", 0, false, true, {100, 100, 100, 100, 100}},
    {"Terrain detail", "terrain_detail", 0, 3, 1, "", DETAILS, false, true,
        {3, 2, 1, 0, 0}},
    {"Ground", "ground_textures", 0, 1, 1, "", GROUNDS, false, true,
        {1, 1, 1, 1, 1}},
    {"Lighting", "lighting", 0, 1, 1, "", OFF_ON, false, true,
        {1, 1, 1, 1, 1}},
    {"Vegetation cards", "vegetation_cards", 1, 4, 1, "", 0, false, true,
        {1, 2, 3, 4, 4}},
    {"Vegetation LOD floor", "vegetation_lod", 0, 2, 1, "", 0, false, true,
        {2, 1, 0, 0, 0}},
    {"Vegetation density (1/N)", "vegetation_density", 1, 16, 1, "", 0,
        false, true, {6, 4, 3, 2, 1}},
    {"Texture size", "texture_size", 0, 2, 1, "", DETAILS, true, true,
        {2, 0, 0, 0, 0}},
    {"Texture compression", "texture_compression", 0, 1, 1, "", OFF_ON,
        true, true, {1, 1, 1, 0, 0}},
    {"Texture filter", "texture_filter", 0, 3, 1, "", FILTERS, false, true,
        {0, 0, 1, 2, 3}},
    {"Fog", "fog", 0, 1, 1, "", OFF_ON, false, true, {1, 1, 1, 1, 1}},
    {"Sky", "sky", 0, 1, 1, "", OFF_ON, false, true, {1, 1, 1, 1, 1}},
    {"Frame rate limit", "frame_limit", 0, 2, 1, "", LIMITS, false, false,
        {0, 0, 0, 0, 0}},
    {"Vertical sync", "vertical_sync", 0, 1, 1, "", OFF_ON, false, false,
        {1, 1, 1, 1, 1}},
    {"Background loading", "background_loading", 0, 1, 1, "", LOADINGS,
        false, false, {1, 1, 1, 1, 1}},
    {"Full screen", "full_screen", 0, 1, 1, "", OFF_ON, true, false,
        {0, 0, 0, 0, 0}},
    {"Full screen resolution", 0, 0, 0, 1, "", 0, true, false,
        {0, 0, 0, 0, 0}},
    {"Save settings to file", 0, 0, 0, 0, "", 0, false, false,
        {0, 0, 0, 0, 0}},
    {"Load settings from file", 0, 0, 0, 0, "", 0, false, false,
        {0, 0, 0, 0, 0}},
    {"Exit to Windows", 0, 0, 0, 0, "", 0, false, false, {0, 0, 0, 0, 0}}
};

static const char* const SECTION = "Settings";

int values[COUNT];
static int startValues[COUNT];

// What the menu shows after the names of the two buttons.
static std::string saveText = "Enter";
static std::string loadText = "Enter";

const char* presetName(int preset) {
    return PRESETS[preset];
}

const char* label(int index) {
    return items[index].label;
}

// ---------------------------------------------------------------------------
// Screen modes
// ---------------------------------------------------------------------------

static bool smallerMode(const DisplayMode& a, const DisplayMode& b) {
    if (a.width != b.width) return a.width < b.width;
    if (a.height != b.height) return a.height < b.height;
    return a.bits < b.bits;
}

static bool sameMode(const DisplayMode& a, const DisplayMode& b) {
    return a.width == b.width && a.height == b.height && a.bits == b.bits;
}

const std::vector<DisplayMode>& displayModes() {
    static std::vector<DisplayMode> modes;
    if (!modes.empty())
        return modes;

    DisplayMode desktop;
    desktop.width = GetSystemMetrics(SM_CXSCREEN);
    desktop.height = GetSystemMetrics(SM_CYSCREEN);
    HDC screen = GetDC(0);
    desktop.bits = GetDeviceCaps(screen, BITSPIXEL);
    ReleaseDC(0, screen);
    modes.push_back(desktop);

    DEVMODEA device;
    ZeroMemory(&device, sizeof(device));
    device.dmSize = sizeof(device);

    for (DWORD i = 0; EnumDisplaySettingsA(0, i, &device); ++i) {
        DisplayMode mode;
        mode.width = (int)device.dmPelsWidth;
        mode.height = (int)device.dmPelsHeight;
        mode.bits = (int)device.dmBitsPerPel;
        if (mode.width >= 640 && mode.height >= 480 && mode.bits >= 16)
            modes.push_back(mode);
    }

    // The same mode is listed once for every refresh rate.
    std::sort(modes.begin(), modes.end(), smallerMode);
    modes.erase(
        std::unique(modes.begin(), modes.end(), sameMode), modes.end()
    );

    // Start from the mode of the desktop.
    for (std::size_t i = 0; i < modes.size(); ++i) {
        if (sameMode(modes[i], desktop))
            values[RESOLUTION] = (int)i;
    }

    return modes;
}

// ---------------------------------------------------------------------------
// Changes
// ---------------------------------------------------------------------------

// Show the preset that matches the values, if any.
static void findPreset() {
    values[PRESET] = PRESET_COUNT;

    for (int preset = PRESET_COUNT - 1; preset >= 0; --preset) {
        bool same = true;
        for (int i = 0; i < COUNT; ++i) {
            if (items[i].quality && values[i] != items[i].presets[preset])
                same = false;
        }
        if (same)
            values[PRESET] = preset;
    }
}

void usePreset(int preset) {
    for (int i = 0; i < COUNT; ++i) {
        if (items[i].quality)
            values[i] = items[i].presets[preset];
    }
    values[PRESET] = preset;
}

void fixDistances() {
    values[LOAD_DISTANCE] =
        std::max(values[LOAD_DISTANCE], values[VIEW_DISTANCE]);
    values[UNLOAD_DISTANCE] =
        std::max(values[UNLOAD_DISTANCE], values[LOAD_DISTANCE] + 100);
}

void change(int index, int direction) {
    const Item& item = items[index];
    int& value = values[index];

    if (index == PRESET) {
        if (value == PRESET_COUNT)
            usePreset(direction > 0 ? 0 : PRESET_COUNT - 1);
        else
            usePreset(std::max(
                0, std::min(PRESET_COUNT - 1, value + direction)
            ));
        return;
    }

    saveText = "Enter";
    loadText = "Enter";

    int step = item.step;
    if (index == VIEW_DISTANCE || index == LOAD_DISTANCE
        || index == UNLOAD_DISTANCE) {
        // Short distances need smaller steps than long ones.
        int from = direction > 0 ? value : value - 1;
        step = from < 1000 ? 100 : from < 3000 ? 200 : 1000;
    }

    int maximum = index == RESOLUTION
        ? (int)displayModes().size() - 1
        : item.maximum;
    value = std::max(
        item.minimum, std::min(maximum, value + direction * step)
    );

    fixDistances();
    findPreset();
}

std::string valueText(int index) {
    const Item& item = items[index];
    const int value = values[index];
    char text[80];

    if (index == EXIT)
        return "Home";
    if (index == SAVE)
        return saveText;
    if (index == LOAD)
        return fileFound() ? loadText : "no settings file found";

    if (index == RESOLUTION) {
        const DisplayMode& mode = displayModes()[value];
        std::sprintf(
            text, "%d x %d, %d-bit", mode.width, mode.height, mode.bits
        );
    } else if (item.names) {
        std::sprintf(text, "%s", item.names[value]);
    } else {
        std::sprintf(text, "%d%s", value, item.unit);
    }

    std::string result = text;
    if (item.nextStart && value != startValues[index])
        result += " (at the next start)";
    return result;
}

void rememberStart() {
    std::copy(values, values + COUNT, startValues);
}

// ---------------------------------------------------------------------------
// Settings file
// ---------------------------------------------------------------------------

// The file is next to the program. If that folder is write protected, for
// example on a CD, it is in the user's application data folder.
static std::string programFile() {
    return common::programFolder() + "\\settings.ini";
}

static std::string userFile() {
    char folder[MAX_PATH];
    DWORD length = GetEnvironmentVariableA("APPDATA", folder, sizeof(folder));
    return length > 0 && length < sizeof(folder)
        ? std::string(folder) + "\\Historyviewer settings.ini"
        : "";
}

static std::string existingFile() {
    if (common::fileExists(programFile()))
        return programFile();
    return common::fileExists(userFile()) ? userFile() : "";
}

bool fileFound() {
    return !existingFile().empty();
}

void useDefaults() {
    usePreset(1);
    for (int i = 0; i < COUNT; ++i) {
        if (!items[i].quality && i != RESOLUTION && i != PRESET)
            values[i] = items[i].presets[0];
    }
    displayModes();
}

bool load() {
    const std::string file = existingFile();
    if (file.empty())
        return false;

    useDefaults();
    for (int i = 0; i < COUNT; ++i) {
        if (!items[i].key)
            continue;

        int value = (int)GetPrivateProfileIntA(
            SECTION, items[i].key, -1, file.c_str()
        );
        if (value >= 0) {
            values[i] = std::max(
                items[i].minimum, std::min(items[i].maximum, value)
            );
        }
    }

    const std::vector<DisplayMode>& modes = displayModes();
    DisplayMode mode;
    if (std::sscanf(
            common::iniText(file, SECTION, "resolution").c_str(),
            "%dx%dx%d", &mode.width, &mode.height, &mode.bits
        ) == 3) {
        for (std::size_t i = 0; i < modes.size(); ++i) {
            if (sameMode(modes[i], mode))
                values[RESOLUTION] = (int)i;
        }
    }

    fixDistances();
    findPreset();
    saveText = "Enter";
    loadText = "loaded";
    return true;
}

// Every value gets a comment that tells what can be written there.
static bool write(const std::string& filename) {
    if (filename.empty())
        return false;

    std::ofstream file(filename.c_str(), std::ios::binary);
    file << "; Graphics settings of Historyviewer. This is the preset "
        "\"Custom settings\".\r\n"
        "; Delete this file to get rid of it.\r\n\r\n"
        "[" << SECTION << "]\r\n";

    for (int i = 0; i < COUNT; ++i) {
        const Item& item = items[i];
        if (!item.key)
            continue;

        file << "; " << item.label << ": ";
        if (item.names) {
            for (int value = item.minimum; value <= item.maximum; ++value) {
                file << (value > item.minimum ? ", " : "")
                    << value << " = " << item.names[value];
            }
        } else {
            file << item.minimum << " to " << item.maximum << item.unit;
        }
        file << "\r\n" << item.key << " = " << values[i] << "\r\n";
    }

    const DisplayMode& mode = displayModes()[values[RESOLUTION]];
    file << "; Full screen resolution: width x height x bits\r\n"
        "resolution = " << mode.width << "x" << mode.height
        << "x" << mode.bits << "\r\n";
    file.close();
    return !file.fail();
}

bool save() {
    const bool saved = write(programFile()) || write(userFile());
    saveText = saved ? "saved" : "cannot write the file";
    loadText = "Enter";
    return saved;
}

} // namespace settings

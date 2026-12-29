#include "settings.h"

#include <algorithm>
#include <cstdio>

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
    "Very low", "Low", "Medium", "High", "Ultra", "own settings"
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
    {"View distance", "ViewDistance", 200, 20000, 0, " m", 0, false, true,
        {400, 800, 1200, 10000, 20000}},
    {"Load radius", "LoadRadius", 200, 20000, 0, " m", 0, false, true,
        {400, 800, 1200, 10000, 20000}},
    {"Unload radius", "UnloadRadius", 300, 25000, 0, " m", 0, false, true,
        {600, 1100, 1500, 15000, 25000}},
    {"Cache", "CacheMB", 32, 512, 16, " MB", 0, false, true,
        {32, 48, 96, 192, 512}},
    {"Buildings up to", "BuildingDistance", 25, 100, 25,
        "% of view distance", 0, false, true, {100, 100, 100, 100, 100}},
    {"Roads up to", "RoadDistance", 25, 100, 25,
        "% of view distance", 0, false, true, {100, 100, 100, 100, 100}},
    {"Small parts up to", "DetailDistance", 0, 2000, 50, " m", 0,
        false, true, {100, 200, 300, 600, 2000}},
    {"Vegetation up to", "VegetationDistance", 25, 100, 25,
        "% of view distance", 0, false, true, {100, 100, 100, 100, 100}},
    {"Terrain detail", "TerrainDetail", 0, 3, 1, "", DETAILS, false, true,
        {3, 2, 1, 0, 0}},
    {"Ground", "GroundTextures", 0, 1, 1, "", GROUNDS, false, true,
        {1, 1, 1, 1, 1}},
    {"Lighting", "Lighting", 0, 1, 1, "", OFF_ON, false, true,
        {1, 1, 1, 1, 1}},
    {"Vegetation cards", "VegetationCards", 1, 4, 1, "", 0, false, true,
        {1, 2, 3, 4, 4}},
    {"Vegetation LOD floor", "VegetationLod", 0, 2, 1, "", 0, false, true,
        {2, 1, 0, 0, 0}},
    {"Vegetation density (1/N)", "VegetationDensity", 1, 16, 1, "", 0,
        false, true, {6, 4, 3, 2, 1}},
    {"Texture size", "TextureSize", 0, 2, 1, "", DETAILS, true, true,
        {2, 0, 0, 0, 0}},
    {"Texture compression", "TextureCompression", 0, 1, 1, "", OFF_ON,
        true, true, {1, 1, 1, 0, 0}},
    {"Texture filter", "TextureFilter", 0, 3, 1, "", FILTERS, false, true,
        {0, 0, 1, 2, 3}},
    {"Fog", "Fog", 0, 1, 1, "", OFF_ON, false, true, {1, 1, 1, 1, 1}},
    {"Sky", "Sky", 0, 1, 1, "", OFF_ON, false, true, {1, 1, 1, 1, 1}},
    {"Frame rate limit", "FrameLimit", 0, 2, 1, "", LIMITS, false, false,
        {0, 0, 0, 0, 0}},
    {"Vertical sync", "VerticalSync", 0, 1, 1, "", OFF_ON, false, false,
        {1, 1, 1, 1, 1}},
    {"Background loading", "BackgroundLoading", 0, 1, 1, "", LOADINGS,
        false, false, {1, 1, 1, 1, 1}},
    {"Full screen", "FullScreen", 0, 1, 1, "", OFF_ON, true, false,
        {0, 0, 0, 0, 0}},
    {"Full screen resolution", 0, 0, 0, 1, "", 0, true, false,
        {0, 0, 0, 0, 0}},
    {"Exit to Windows", 0, 0, 0, 0, "", 0, false, false, {0, 0, 0, 0, 0}}
};

static const char* const SECTION = "Graphics";

int values[COUNT];
static int startValues[COUNT];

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
        return "button";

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
static std::string filename() {
    static std::string result;
    if (!result.empty())
        return result;

    result = common::programFolder() + "\\Historyviewer.ini";
    HANDLE file = CreateFileA(
        result.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
        0, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, 0
    );

    if (file != INVALID_HANDLE_VALUE) {
        CloseHandle(file);
    } else {
        char folder[MAX_PATH];
        DWORD length =
            GetEnvironmentVariableA("APPDATA", folder, sizeof(folder));
        if (length > 0 && length < sizeof(folder))
            result = std::string(folder) + "\\Historyviewer.ini";
    }

    return result;
}

bool load() {
    const std::string file = filename();

    usePreset(1);
    for (int i = 0; i < COUNT; ++i) {
        if (!items[i].quality)
            values[i] = items[i].presets[0];
    }
    const std::vector<DisplayMode>& modes = displayModes();

    bool found = false;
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
            found = true;
        }
    }

    char text[80];
    DisplayMode mode;
    GetPrivateProfileStringA(
        SECTION, "Resolution", "", text, sizeof(text), file.c_str()
    );
    if (std::sscanf(
            text, "%dx%dx%d", &mode.width, &mode.height, &mode.bits
        ) == 3) {
        for (std::size_t i = 0; i < modes.size(); ++i) {
            if (sameMode(modes[i], mode))
                values[RESOLUTION] = (int)i;
        }
    }

    fixDistances();
    findPreset();
    return found;
}

void save() {
    const std::string file = filename();
    char text[80];

    for (int i = 0; i < COUNT; ++i) {
        if (!items[i].key)
            continue;
        std::sprintf(text, "%d", values[i]);
        WritePrivateProfileStringA(
            SECTION, items[i].key, text, file.c_str()
        );
    }

    const DisplayMode& mode = displayModes()[values[RESOLUTION]];
    std::sprintf(text, "%dx%dx%d", mode.width, mode.height, mode.bits);
    WritePrivateProfileStringA(SECTION, "Resolution", text, file.c_str());
}

} // namespace settings

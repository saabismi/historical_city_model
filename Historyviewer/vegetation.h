#ifndef VEGETATION_H_INCLUDED
#define VEGETATION_H_INCLUDED

#include "common.h"

#include <cstddef>
#include <string>
#include <vector>

namespace vegetation {

// One plant instance from a VEG1 file.
struct Plant {
    unsigned int asset; // Numeric species-variant identifier.
    float east;         // East offset from the vegetation tile origin.
    float south;        // South offset from the vegetation tile origin.
    float elevation;    // Absolute source elevation.
    float heightScale;  // Multiplier for asset card height.
    float widthScale;   // Multiplier for asset card width.
    float yaw;          // Crossed-card orientation in radians.
    float tint;         // RGB brightness multiplier.
    float priority;     // Stable density priority.
};

// One spatially grouped vegetation cell.
struct Cell {
    std::vector<Plant> plants; // Instances belonging to this cell.

    // Absolute bounds in easting, elevation, and south-coordinate space.
    // South coordinate here is negative absolute northing.
    double xmin, xmax;
    double ymin, ymax;
    double zmin, zmax;
};

// Plants of one asset that lie next to each other in graphics memory.
struct PlantRun {
    unsigned int asset;
    unsigned int first;
    unsigned int count;
};

// Resident placement data for one tile.
struct Data {
    double xmin;             // Absolute tile easting origin.
    double ymax;             // Absolute tile northing origin.
    std::vector<Cell> cells; // Occupied viewer cells.
    Cell bounds;             // Bounds of all cells, without plants.

    // Copy in graphics memory, made when the tile is first drawn far away
    // and again when the card or density setting changes.
    common::Buffer buffer;
    std::vector<PlantRun> runs;
    std::vector<unsigned int> counts; // Shown plants of each asset.
    unsigned int bufferPlants;
    int bufferCards;
    int bufferDensity;

    Data();
    ~Data();

    std::size_t bytes() const; // Approximate resident CPU storage.
};

// Initialize shared textures and indexes.
// Call on the main thread AFTER creating the OpenGL context.
bool initialize(const std::string& folder, std::string& error);

// Return the VEG filename associated with a terrain filename.
// An empty result means there is no corresponding vegetation tile.
std::string filenameForTerrain(const std::string& terrainFilename);

// Load placement data on the background thread.
// Cancellation callback is your existing loaderShouldStop().
Data* load(const std::string& filename, bool (*cancelled)());

// Configure range, density, and available LODs for Low/Medium/High.
void setPreset(int preset);

// Configure the number of upright intersecting billboard cards.
// Presets use 2 for Low, 3 for Medium, and 4 for High.
void setBillboardCount(int count);

// Override preset detail without changing tile residency or tile readiness.
// densityDivisor renders approximately one of every N placements.
void setRenderSettings(
    int minimumLod,
    int billboardCount,
    int densityDivisor
);

// Largest amount of graphics memory used for plants.
void setBufferLimit(std::size_t bytes);

// Begin one frame's vegetation collection.
void beginFrame();

// Collect the visible plants of one tile.
void collect(Data* data, const common::View& view);

// Draw the collected plants and restore OpenGL state.
void draw();

// Delete shared OpenGL textures. Call before destroying the context.
void shutdown();

// On-screen statistics/toggle.
extern bool enabled;
extern unsigned long drawnPlants;

} // namespace vegetation

#endif

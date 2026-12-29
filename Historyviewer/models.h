#ifndef MODELS_H_INCLUDED
#define MODELS_H_INCLUDED

#include "common.h"

#include <map>
#include <string>
#include <vector>

// Textured models that belong to terrain tiles: buildings and roads.

namespace models {

// Vertex layout in the BLD2 and ROAD1 files: eight float32 values.
struct Vertex {
    float x, y, z;    // Position relative to the item: east, up, south.
    float nx, ny, nz; // Surface normal.
    float u, v;       // Repeating texture coordinates.
};

// Triangles of one item that share a texture.
struct Group {
    unsigned int material; // Texture number, or 0xFFFFFFFF for untextured.
    unsigned int first;    // First vertex in Data::vertices.
    unsigned int count;
};

// One building or one piece of road, stored only in its owner tile.
struct Item {
    double easting;
    double northing;
    double elevation;

    float minimum[3]; // Full bounds around the item's position.
    float maximum[3];

    unsigned int firstGroup; // First group in Data::groups.
    unsigned int groupCount;

    bool detail; // Small parts, drawn only near the camera.
};

// The items of one terrain tile.
struct Data {
    std::vector<Item> items;
    std::vector<Group> groups;
    std::vector<Vertex> vertices; // Empty once they are in graphics memory.
    common::Buffer buffer;

    Data() : buffer(common::VERTEX_BUFFER) {}

    // Move the vertices to graphics memory if possible. Main thread only.
    void upload();

    std::size_t bytes() const;
};

// What differs between the file types.
struct Format {
    const char* name;          // Used in messages, for example "building".
    const char* title;         // First line of the text files, "BUILDING".
    const char* signature;     // First bytes of a tile file.
    std::size_t extraBytes;    // Unused bytes after an item's bounds.
    unsigned int maximumItems;
    std::size_t maximumVertices;
    bool swapTextureAxes;
};

extern const Format BUILDINGS;
extern const Format ROADS;

class Layer {
public:
    explicit Layer(const Format& layerFormat);

    // Load the textures and the list of tile files. Call on the main thread
    // after creating the OpenGL context.
    bool initialize(const std::string& folder, std::string& error);

    // Tile file for a terrain file, or empty if the tile has none.
    std::string filenameForTerrain(const std::string& terrainFilename) const;

    // Read a tile file without OpenGL calls, for the background thread.
    // An empty filename is normal and returns null. Without details the
    // small parts are left out, which saves memory in tiles far away.
    Data* load(
        const std::string& filename,
        bool details,
        bool (*cancelled)()
    );

    void setMaximumDistance(double distance);
    void setDetailDistance(double distance); // For items of small parts.

    // Draw the visible tiles of one frame: begin, render each tile, end.
    // The modelview matrix must hold only the camera rotation.
    void begin(bool wireframe, bool lighting);
    void render(const Data* data, const common::View& view);
    void end();

    // Delete the textures while the OpenGL context still exists.
    void shutdown();

    // False for water, wires and other things that a car cannot stand on.
    bool drivable(unsigned int material) const;

    unsigned int indexedTileCount() const;
    long failedLoadCount();

    bool enabled;
    unsigned long drawnItems;
    unsigned long drawnTriangles;

private:
    bool readData(
        std::ifstream& file,
        Data& data,
        bool details,
        bool (*cancelled)()
    );
    void useMaterial(unsigned int material);

    const Format& format;
    std::vector<GLuint> textures;
    std::vector<bool> transparentTextures; // Nets and fences.

    // Not changed after initialize(), so both threads may read these.
    std::vector<bool> drivableMaterials;
    std::map<std::string, std::string> tileFiles;

    double maximumDistance;
    double detailDistance;
    unsigned int currentMaterial;
    float brightness;
    volatile LONG failedLoads;
};

} // namespace models

#endif

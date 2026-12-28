#include "vegetation.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <sstream>
#include <vector>

using namespace common;

namespace vegetation {

static const int TEXTURES_PER_ASSET = 12;

// Distances in metres where the plant pictures change to simpler ones.
static const double SECOND_LOD_DISTANCE = 60;
static const double THIRD_LOD_DISTANCE = 150;

// Shared appearance data for one species variant.
struct Asset {
    float width;       // Unscaled card width in metres.
    float height;      // Unscaled card height in metres.
    float pivotU;      // Horizontal trunk-base image coordinate.
    float pivotV;      // Vertical trunk-base image coordinate.
    GLuint texture[12]; // Four upright cards for each distance LOD.
};

// One corner of a plant card, 20 bytes.
struct BillboardVertex {
    float x, y, z;
    short u, v;
    unsigned char r, g, b, a; // Brightness of the plant.
};

// Shared assets are initialized before the background loader starts.
// They remain read-only until shutdown.
static std::vector<Asset> assets;

// Terrain basename -> full vegetation-file path.
static std::map<std::string, std::string> tileFiles;

// One temporary vertex batch for each asset texture.
static std::vector< std::vector<BillboardVertex> > batches;

// Tiles of this frame that are drawn from graphics memory.
struct BufferedTile {
    const Data* data;
    double x, y, z; // Tile origin relative to the camera.
};
static std::vector<BufferedTile> bufferedTiles;

static int minimumLOD = 0;          // Low preset can omit near detail.
static int billboardCount = 3;      // Low uses 2, Medium 3, High 4.
static double maximumDistance = 1200; // Farthest plants, in metres.
static int densityDivisor = 1;      // Render one of every N placements.
static std::size_t bufferLimit = 0; // Graphics memory for plants, in bytes.
static std::size_t bufferTotal = 0; // In use at the moment.
static bool bufferBuilt = false;    // At most one tile is built per frame.

bool enabled = true;
unsigned long drawnPlants = 0;


// Initialize assets and the filename-based terrain/vegetation mapping.
bool initialize(const std::string& folder, std::string& error) {
    shutdown();

    std::ifstream file((folder + "\\assets.txt").c_str());
    std::string line;

    if (!readLine(file, line) || line != "VEGETATION_ASSETS_V4") {
        error = "Cannot read vegetation assets.txt.";
        return false;
    }

    unsigned int count = 0;
    if (!readLine(file, line)) return false;
    {
        std::istringstream input(line);
        if (!(input >> count) || count == 0 || count > 1000) {
            error = "Invalid vegetation asset count.";
            return false;
        }
    }

    assets.resize(count);

    // Initialize texture IDs before any possible failure cleanup.
    for (unsigned int i = 0; i < count; ++i)
        std::memset(assets[i].texture, 0, sizeof(assets[i].texture));

    for (unsigned int i = 0; i < count; ++i) {
        unsigned int identifier = 0;
        Asset& asset = assets[i];

        if (!readLine(file, line)) {
            error = "Truncated assets.txt.";
            shutdown();
            return false;
        }

        std::istringstream input(line);
        if (!(input >> identifier >> asset.width >> asset.height
                    >> asset.pivotU >> asset.pivotV)
            || identifier != i
            || asset.width <= 0 || asset.height <= 0
            || asset.pivotU < 0 || asset.pivotU > 1
            || asset.pivotV < 0 || asset.pivotV > 1) {
            error = "Invalid vegetation asset dimensions or ID.";
            shutdown();
            return false;
        }

        for (int texture = 0; texture < TEXTURES_PER_ASSET; ++texture) {
            if (!readLine(file, line)) {
                error = "Missing vegetation texture path.";
                shutdown();
                return false;
            }

            std::string path = joinPath(folder, line);
            asset.texture[texture] =
                loadTexture(path, TEXTURE_CUTOUT);

            if (!asset.texture[texture]) {
                error = "Cannot load vegetation texture:\n" + path;
                shutdown();
                return false;
            }
        }
    }

    std::ifstream index(
        (folder + "\\vegetation_index.txt").c_str()
    );

    if (!readLine(index, line) || line != "VEGETATION_INDEX_V1") {
        error = "Cannot read vegetation_index.txt.";
        shutdown();
        return false;
    }

    if (!readLine(index, line)) {
        error = "Missing vegetation tile count.";
        shutdown();
        return false;
    }

    {
        std::istringstream input(line);
        if (!(input >> count) || count > 100000) {
            error = "Invalid vegetation tile count.";
            shutdown();
            return false;
        }
    }

    for (unsigned int i = 0; i < count; ++i) {
        std::string terrainName;
        std::string vegetationName;

        if (!readLine(index, terrainName)
            || !readLine(index, vegetationName)) {
            error = "Truncated vegetation_index.txt.";
            shutdown();
            return false;
        }

        std::string filename = joinPath(folder, vegetationName);

        if (!fileExists(filename)) {
            std::string warning =
                "Vegetation file missing, skipping: " + filename + "\n";
            OutputDebugStringA(warning.c_str());
            continue;
        }

        std::string key = fileKey(terrainName);

        if (tileFiles.find(key) != tileFiles.end()) {
            error = "Duplicate terrain entry in vegetation_index.txt:\n"
                + terrainName;
            shutdown();
            return false;
        }

        tileFiles[key] = filename;
    }

    batches.resize(assets.size() * TEXTURES_PER_ASSET);
    glBindTexture(GL_TEXTURE_2D, 0);
    return true;
}


std::string filenameForTerrain(const std::string& terrainFilename) {
    std::map<std::string, std::string>::const_iterator found =
        tileFiles.find(fileKey(terrainFilename));

    return found == tileFiles.end() ? "" : found->second;
}


Data::Data()
    : xmin(0), ymax(0),
      buffer(VERTEX_BUFFER),
      bufferPlants(0), bufferCards(0), bufferDensity(0) {}

Data::~Data() {
    // The loader thread also deletes tiles, but never one with a buffer.
    if (!buffer.empty())
        bufferTotal -= buffer.bytes();
}

// Memory of the placements. Plants in graphics memory have a limit of their
// own and are not included.
std::size_t Data::bytes() const {
    std::size_t total = sizeof(Data) + cells.capacity() * sizeof(Cell);
    for (std::size_t i = 0; i < cells.size(); ++i)
        total += cells[i].plants.capacity() * sizeof(Plant);
    return total;
}


// Read one VEG1 file and compute conservative cell bounds.
// Reads fields individually rather than relying on C++ struct packing.
Data* load(const std::string& filename, bool (*cancelled)()) {
    if (filename.empty() || cancelled()) return 0;

    std::ifstream file(filename.c_str(), std::ios::binary);
    if (!file) return 0;

    char magic[4];
    double xmin, ymax;
    float cellSize;
    unsigned int cellCount, plantCount;

    if (!readBytes(file, magic, 4)
        || std::memcmp(magic, "VEG1", 4) != 0
        || !readBytes(file, &xmin, 8)
        || !readBytes(file, &ymax, 8)
        || !readBytes(file, &cellSize, 4)
        || !readBytes(file, &cellCount, 4)
        || !readBytes(file, &plantCount, 4)
        || cellSize <= 0
        || cellCount > 100000
        || plantCount > 2000000)
        return 0;

    Data* data = new Data;
    data->xmin = xmin;
    data->ymax = ymax;
    data->cells.reserve(cellCount);

    unsigned int totalRead = 0;

    for (unsigned int i = 0; i < cellCount; ++i) {
        if (cancelled()) {
            delete data;
            return 0;
        }

        unsigned int column, row, count;
        if (!readBytes(file, &column, 4)
            || !readBytes(file, &row, 4)
            || !readBytes(file, &count, 4)
            || totalRead > plantCount
            || count > plantCount - totalRead) {
            delete data;
            return 0;
        }

        totalRead += count;

        Cell cell;
        const double infinity = std::numeric_limits<double>::max();
        cell.xmin = cell.ymin = cell.zmin = infinity;
        cell.xmax = cell.ymax = cell.zmax = -infinity;
        cell.plants.reserve(count);

        for (unsigned int j = 0; j < count; ++j) {
            if ((j % 256) == 0 && cancelled()) {
                delete data;
                return 0;
            }

            Plant plant;
            float values[8];

            if (!readBytes(file, &plant.asset, 4)
                || !readBytes(file, values, sizeof(values))) {
                delete data;
                return 0;
            }

            bool valid = plant.asset < assets.size();
            for (int k = 0; k < 8; ++k)
                if (!(values[k] == values[k])
                    || values[k] < -1e20f || values[k] > 1e20f)
                    valid = false;

            // Keep the rest of the tile renderable when one generated
            // placement is corrupt or references a missing asset.
            if (!valid || values[3] <= 0 || values[4] <= 0)
                continue;

            plant.east = values[0];
            plant.south = values[1];
            plant.elevation = values[2];
            plant.heightScale = values[3];
            plant.widthScale = values[4];
            plant.yaw = values[5];
            plant.tint = values[6];
            plant.priority = values[7];

            const Asset& asset = assets[plant.asset];
            double width = asset.width * plant.widthScale;
            double height = asset.height * plant.heightScale;

            // A fully facing card may tilt in any direction.
            // Bound it by a sphere around its trunk-base pivot.
            double horizontalExtent = width * std::max(
                asset.pivotU, 1.0f - asset.pivotU
            );

            double verticalExtent = height * std::max(
                asset.pivotV, 1.0f - asset.pivotV
            );

            double radius = std::sqrt(
                horizontalExtent * horizontalExtent
                + verticalExtent * verticalExtent
            );

            double x = xmin + plant.east;
            double y = plant.elevation;
            double z = -ymax + plant.south;

            cell.xmin = std::min(cell.xmin, x - radius);
            cell.xmax = std::max(cell.xmax, x + radius);
            cell.ymin = std::min(cell.ymin, y - radius);
            cell.ymax = std::max(cell.ymax, y + radius);
            cell.zmin = std::min(cell.zmin, z - radius);
            cell.zmax = std::max(cell.zmax, z + radius);


            cell.plants.push_back(plant);
        }

        if (!cell.plants.empty())
            data->cells.push_back(cell);
    }

    if (totalRead != plantCount || cancelled()) {
        delete data;
        return 0;
    }

    // Bounds of the whole tile, for quick rejection.
    Cell& all = data->bounds;
    all.xmin = all.ymin = all.zmin = std::numeric_limits<double>::max();
    all.xmax = all.ymax = all.zmax = -all.xmin;

    for (std::size_t i = 0; i < data->cells.size(); ++i) {
        const Cell& cell = data->cells[i];
        all.xmin = std::min(all.xmin, cell.xmin);
        all.xmax = std::max(all.xmax, cell.xmax);
        all.ymin = std::min(all.ymin, cell.ymin);
        all.ymax = std::max(all.ymax, cell.ymax);
        all.zmin = std::min(all.zmin, cell.zmin);
        all.zmax = std::max(all.zmax, cell.zmax);
    }

    return data;
}


void setRenderSettings(
    int lod,
    int cards,
    int density,
    double distance
) {
    minimumLOD = std::max(0, std::min(2, lod));
    billboardCount = std::max(1, std::min(4, cards));
    densityDivisor = std::max(1, std::min(16, density));
    maximumDistance = distance;
}

void setBufferLimit(std::size_t bytes) {
    bufferLimit = bytes;
}

static unsigned int placementHash(const Plant& plant) {
    unsigned int hash = 2166136261u;
    const unsigned int values[] = {
        plant.asset,
        (unsigned int)std::floor(plant.east * 10.0f),
        (unsigned int)std::floor(plant.south * 10.0f),
    };
    for (std::size_t i = 0; i < sizeof(values) / sizeof(values[0]); ++i) {
        hash ^= values[i];
        hash *= 16777619u;
    }
    return hash;
}

// Plants left out by the density setting. Always the same ones.
static bool plantShown(const Plant& plant) {
    return densityDivisor <= 1
        || placementHash(plant) % densityDivisor == 0;
}

// Clear frame data while retaining allocated capacity.
void beginFrame() {
    drawnPlants = 0;
    bufferBuilt = false;
    bufferedTiles.clear();

    for (std::size_t i = 0; i < batches.size(); ++i)
        batches[i].clear();
}

// Write one vertical card. directionX/directionZ is its horizontal right
// direction.
static void writeCard(
    BillboardVertex* vertices,
    const Asset& asset,
    const Plant& plant,
    double x, double y, double z,
    double directionX, double directionZ
) {
    double width = asset.width * plant.widthScale;
    double height = asset.height * plant.heightScale;

    double left = -asset.pivotU * width;
    double right = (1 - asset.pivotU) * width;
    double bottom = -asset.pivotV * height;
    double top = (1 - asset.pivotV) * height;

    const double offsets[4] = { left, right, right, left };
    const double elevations[4] = { bottom, bottom, top, top };
    const short u[4] = { 0, 1, 1, 0 };
    const short v[4] = { 0, 0, 1, 1 };

    unsigned char tint = (unsigned char)(
        std::max(0.0f, std::min(1.0f, plant.tint)) * 255.0f + 0.5f
    );

    for (int i = 0; i < 4; ++i) {
        BillboardVertex& vertex = vertices[i];
        vertex.x = (float)(x + directionX * offsets[i]);
        vertex.y = (float)(y + elevations[i]);
        vertex.z = (float)(z + directionZ * offsets[i]);
        vertex.u = u[i];
        vertex.v = v[i];
        vertex.r = vertex.g = vertex.b = tint;
        vertex.a = 255;
    }
}

// Horizontal directions of a plant's cards, 45 degrees apart.
static void cardDirections(const Plant& plant, double directions[4][2]) {
    const double half = 0.70710678118654752;
    double c = std::cos(plant.yaw);
    double s = std::sin(plant.yaw);

    directions[0][0] = c;
    directions[0][1] = s;
    directions[1][0] = (c - s) * half;
    directions[1][1] = (s + c) * half;
    directions[2][0] = -s;
    directions[2][1] = c;
    directions[3][0] = (-s - c) * half;
    directions[3][1] = (c - s) * half;
}

// Prepare a tile's plants in graphics memory, grouped first by card and
// then by asset, so that every group can be drawn with one call. Returns
// false when the tile has to be drawn from ordinary memory.
static bool prepareBuffer(Data& data) {
    if (!data.buffer.empty()
        && data.bufferCards == billboardCount
        && data.bufferDensity == densityDivisor) {
        return true;
    }

    // A single card turns to the camera, so it cannot be prepared.
    if (!buffersSupported() || billboardCount == 1)
        return false;

    if (!data.buffer.empty()) {
        bufferTotal -= data.buffer.bytes();
        data.buffer.release();
    }

    if (bufferBuilt)
        return false;

    // Count the plants only when the density setting has changed.
    if (data.bufferDensity != densityDivisor) {
        data.counts.assign(assets.size(), 0);
        data.bufferPlants = 0;
        data.bufferDensity = densityDivisor;

        for (std::size_t i = 0; i < data.cells.size(); ++i) {
            const std::vector<Plant>& plants = data.cells[i].plants;
            for (std::size_t j = 0; j < plants.size(); ++j) {
                if (plantShown(plants[j])) {
                    ++data.counts[plants[j].asset];
                    ++data.bufferPlants;
                }
            }
        }
    }

    const unsigned int total = data.bufferPlants;
    const std::size_t bytes = (std::size_t)total * billboardCount * 4
        * sizeof(BillboardVertex);

    if (total == 0 || bufferTotal + bytes > bufferLimit)
        return false;

    data.runs.clear();
    std::vector<unsigned int> next(assets.size(), 0);
    unsigned int first = 0;

    for (std::size_t asset = 0; asset < assets.size(); ++asset) {
        next[asset] = first;
        if (data.counts[asset]) {
            PlantRun run;
            run.asset = (unsigned int)asset;
            run.first = first;
            run.count = data.counts[asset];
            data.runs.push_back(run);
        }
        first += data.counts[asset];
    }

    std::vector<BillboardVertex> vertices(
        (std::size_t)total * billboardCount * 4
    );

    for (std::size_t i = 0; i < data.cells.size(); ++i) {
        const std::vector<Plant>& plants = data.cells[i].plants;
        for (std::size_t j = 0; j < plants.size(); ++j) {
            const Plant& plant = plants[j];
            if (!plantShown(plant))
                continue;

            unsigned int position = next[plant.asset]++;
            double directions[4][2];
            cardDirections(plant, directions);

            for (int card = 0; card < billboardCount; ++card) {
                writeCard(
                    &vertices[((std::size_t)card * total + position) * 4],
                    assets[plant.asset],
                    plant,
                    plant.east,
                    plant.elevation - data.bounds.ymin,
                    plant.south,
                    directions[card][0], directions[card][1]
                );
            }
        }
    }

    bufferBuilt = true;
    if (!data.buffer.upload(&vertices[0], bytes)) {
        bufferLimit = bufferTotal; // The graphics card is full.
        return false;
    }

    bufferTotal += bytes;
    data.bufferCards = billboardCount;
    return true;
}

// Box of a cell or a tile relative to the camera.
static void relativeBounds(
    const Cell& cell,
    const View& view,
    double minimum[3],
    double maximum[3]
) {
    minimum[0] = cell.xmin - view.easting;
    maximum[0] = cell.xmax - view.easting;
    minimum[1] = cell.ymin - view.elevation;
    maximum[1] = cell.ymax - view.elevation;
    minimum[2] = cell.zmin + view.northing;
    maximum[2] = cell.zmax + view.northing;
}

void collect(Data* data, const View& view) {
    if (!enabled || !data || data->cells.empty())
        return;

    double minimum[3], maximum[3];
    relativeBounds(data->bounds, view, minimum, maximum);

    const double rangeSquared = maximumDistance * maximumDistance;
    if (!visibleBox(minimum, maximum, view.planes)
        || boxDistanceSquared(minimum, maximum) > rangeSquared) {
        return;
    }

    const double x = data->xmin - view.easting;
    const double z = view.northing - data->ymax;

    // When every plant of the tile uses the simplest pictures, the whole
    // tile can be drawn as it is in graphics memory.
    bool simplest = minimumLOD == 2
        || boxDistanceSquared(minimum, maximum)
            >= THIRD_LOD_DISTANCE * THIRD_LOD_DISTANCE;

    if (simplest && prepareBuffer(*data)) {
        BufferedTile tile;
        tile.data = data;
        tile.x = x;
        tile.y = data->bounds.ymin - view.elevation;
        tile.z = z;
        bufferedTiles.push_back(tile);
        drawnPlants += data->bufferPlants;
        return;
    }

    for (std::size_t i = 0; i < data->cells.size(); ++i) {
        const Cell& cell = data->cells[i];
        relativeBounds(cell, view, minimum, maximum);

        if (!visibleBox(minimum, maximum, view.planes)
            || boxDistanceSquared(minimum, maximum) > rangeSquared) {
            continue;
        }

        for (std::size_t j = 0; j < cell.plants.size(); ++j) {
            const Plant& plant = cell.plants[j];
            if (!plantShown(plant))
                continue;

            const Asset& asset = assets[plant.asset];
            double plantX = x + plant.east;
            double plantY = plant.elevation - view.elevation;
            double plantZ = z + plant.south;
            double centerY = plantY
                + (0.5 - asset.pivotV) * asset.height * plant.heightScale;
            double distanceSquared =
                plantX * plantX + centerY * centerY + plantZ * plantZ;

            int lod = 2;
            if (distanceSquared < SECOND_LOD_DISTANCE * SECOND_LOD_DISTANCE)
                lod = 0;
            else if (distanceSquared
                     < THIRD_LOD_DISTANCE * THIRD_LOD_DISTANCE)
                lod = 1;
            lod = std::max(lod, minimumLOD);

            std::size_t slot =
                plant.asset * TEXTURES_PER_ASSET + lod * 4;
            double directions[4][2];
            cardDirections(plant, directions);

            if (billboardCount == 1) {
                double length = std::max(
                    0.01, std::sqrt(plantX * plantX + plantZ * plantZ)
                );
                directions[0][0] = -plantZ / length;
                directions[0][1] = plantX / length;
            }

            for (int card = 0; card < billboardCount; ++card) {
                std::vector<BillboardVertex>& batch = batches[slot + card];
                batch.resize(batch.size() + 4);
                writeCard(
                    &batch[batch.size() - 4],
                    asset, plant,
                    plantX, plantY, plantZ,
                    directions[card][0], directions[card][1]
                );
            }

            ++drawnPlants;
        }
    }
}

// Tell OpenGL where the card vertices start.
static void useVertices(const char* start) {
    const GLsizei stride = sizeof(BillboardVertex);
    glVertexPointer(3, GL_FLOAT, stride, start);
    glTexCoordPointer(2, GL_SHORT, stride, start + 12);
    glColorPointer(4, GL_UNSIGNED_BYTE, stride, start + 16);
}

// Draw the collected plants with alpha testing, then restore the state.
void draw() {
    if (!enabled) return;

    glPushAttrib(
        GL_ENABLE_BIT | GL_TEXTURE_BIT | GL_COLOR_BUFFER_BIT
        | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT | GL_CURRENT_BIT
    );
    glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);

    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);

    glEnable(GL_TEXTURE_2D);
    glEnable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);

    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);

    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    glDisableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);

    // Near plants, from ordinary memory.
    for (std::size_t i = 0; i < batches.size(); ++i) {
        const std::vector<BillboardVertex>& batch = batches[i];
        if (batch.empty()) continue;

        glBindTexture(
            GL_TEXTURE_2D,
            assets[i / TEXTURES_PER_ASSET].texture[i % TEXTURES_PER_ASSET]
        );
        useVertices((const char*)&batch[0]);
        glDrawArrays(GL_QUADS, 0, (GLsizei)batch.size());
    }

    // Far tiles, from graphics memory.
    for (std::size_t i = 0; i < bufferedTiles.size(); ++i) {
        const BufferedTile& tile = bufferedTiles[i];
        const Data& data = *tile.data;

        data.buffer.bind();
        useVertices(0);
        glPushMatrix();
        glTranslated(tile.x, tile.y, tile.z);

        for (std::size_t j = 0; j < data.runs.size(); ++j) {
            const PlantRun& run = data.runs[j];

            for (int card = 0; card < data.bufferCards; ++card) {
                glBindTexture(
                    GL_TEXTURE_2D, assets[run.asset].texture[8 + card]
                );
                glDrawArrays(
                    GL_QUADS,
                    (card * data.bufferPlants + run.first) * 4,
                    run.count * 4
                );
            }
        }

        glPopMatrix();
        data.buffer.unbind();
    }

    glPopClientAttrib();
    glPopAttrib();
}


// Release shared textures while the OpenGL context is still current.
// Resident Data objects are owned and deleted by main.cpp.
void shutdown() {
    for (std::size_t i = 0; i < assets.size(); ++i)
        for (int j = 0; j < 12; ++j)
            deleteTexture(assets[i].texture[j]);

    bufferedTiles.clear();

    assets.clear();
    tileFiles.clear();
    batches.clear();
}

} // namespace vegetation

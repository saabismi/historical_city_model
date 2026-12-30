#include "car.h"
#include "common.h"
#include "models.h"
#include "settings.h"
#include "vegetation.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <sstream>
#include <string>
#include <vector>

#include <mmsystem.h>

using namespace std;
using common::readBytes;
using common::readLine;

// Names of the generated data folders. The viewer looks for them in several
// places, see findDataFolder().
const string tilesLocation = "espoo2008_terrain_quick";
const string buildingsLocation = "espoo2008_buildings_all";
const string roadsLocation = "espoo2008_roads";

// Contains both the vegetation and the ground materials.
const string landcoverLocation = "espoo2008_landcover_viewer";

// What the program shows. Its name and logo are read from this file, see
// loadProgramInfo().
const string programFile = "program.ini";

const double PI = 3.14159265358979323846;

// Viewer coordinates: X east, Y up, Z south.
struct Vec {
    double x, y, z;

    Vec(double X = 0, double Y = 0, double Z = 0)
        : x(X), y(Y), z(Z) {}

    Vec operator+(const Vec& other) const {
        return Vec(x + other.x, y + other.y, z + other.z);
    }

    Vec operator-(const Vec& other) const {
        return Vec(x - other.x, y - other.y, z - other.z);
    }

    Vec operator*(double scalar) const {
        return Vec(x * scalar, y * scalar, z * scalar);
    }
};

double dot(const Vec& a, const Vec& b) {
    return a.x*b.x + a.y*b.y + a.z*b.z;
}

Vec cross(const Vec& a, const Vec& b) {
    return Vec(
        a.y*b.z - a.z*b.y,
        a.z*b.x - a.x*b.z,
        a.x*b.y - a.y*b.x
    );
}

Vec unit(const Vec& vector) {
    double length = std::sqrt(dot(vector, vector));
    return length > 1e-12
        ? vector * (1.0 / length)
        : Vec(0, 1, 0);
}

bool finiteFloat(float value) {
    return value == value && value > -1e30f && value < 1e30f;
}

// Terrain vertex: position followed by normal.
struct Vertex {
    float x, y, z;
    float nx, ny, nz;
};

// Material of terrain without a ground texture.
const unsigned int NO_GROUND_TEXTURE = 0xFFFFFFFFu;

struct Mesh {
    // The arrays are empty once they are in graphics memory. A mesh with at
    // most 65536 vertices uses the short indices, which are faster on old
    // graphics cards.
    std::vector<Vertex> vertices;
    std::vector<unsigned int> indices;
    std::vector<unsigned short> shortIndices;

    common::Buffer vertexBuffer;
    common::Buffer indexBuffer;
    bool usesShortIndices;
    unsigned int indexCount;

    // Triangles with the same ground texture lie next to each other.
    struct MaterialGroup {
        unsigned int material;
        unsigned int first;
        unsigned int count;
    };
    std::vector<MaterialGroup> materialGroups;

    Mesh()
        : vertexBuffer(common::VERTEX_BUFFER),
          indexBuffer(common::INDEX_BUFFER),
          usesShortIndices(false),
          indexCount(0) {}

    // Move the arrays to graphics memory if possible. Main thread only.
    void upload() {
        if (vertices.empty() || indexCount == 0)
            return;

        bool uploaded = vertexBuffer.upload(
            &vertices[0], vertices.size() * sizeof(Vertex)
        );
        if (uploaded) {
            uploaded = usesShortIndices
                ? indexBuffer.upload(&shortIndices[0], indexCount * 2)
                : indexBuffer.upload(&indices[0], indexCount * 4);
        }

        if (!uploaded) {
            vertexBuffer.release();
            return;
        }

        std::vector<Vertex>().swap(vertices);
        std::vector<unsigned int>().swap(indices);
        std::vector<unsigned short>().swap(shortIndices);
    }

    size_t bytes() const {
        return vertices.capacity() * sizeof(Vertex)
            + indices.capacity() * sizeof(unsigned int)
            + shortIndices.capacity() * sizeof(unsigned short)
            + materialGroups.capacity() * sizeof(MaterialGroup)
            + vertexBuffer.bytes()
            + indexBuffer.bytes();
    }
};

// Ground material map of a tile. The map itself is emptied once the terrain
// triangles have been grouped by it.
struct GroundData {
    unsigned int columns;
    unsigned int rows;
    float resolution;
    std::vector<unsigned short> materials;
};

struct GroundMaterial {
    std::string id;
    GLuint texture;
    float metres; // Width of one repeat.
};

// Each terrain tile may have vegetation and buildings, or neither.
//
// Only building tiles listed in building_index.txt receive a
// buildingFilename. All other terrain tiles work normally.
struct Tile {
    std::string filename;
    std::string vegetationFilename;
    std::string buildingFilename;

    std::string roadFilename;
    std::string groundFilename;
    models::Data* roadsData;
    GroundData* groundData;


    vegetation::Data* plants;
    models::Data* structures;

    double xmin, ymin;
    double xmax, ymax;
    double zmin, zmax;

    Mesh* mesh;
    int loadedLOD;
    int wantedLOD;
    bool loadedDetails; // Small parts of buildings and roads.
    bool wantedDetails;
    bool pending;
    bool failed;
    int incompleteLoads; // Loads where an indexed data file was unreadable.

    Tile()
        : plants(0),
          structures(0),
          roadsData(0),
          groundData(0),
          mesh(0),
          loadedLOD(-1),
          wantedLOD(-1),
          loadedDetails(false),
          wantedDetails(false),
          pending(false),
          failed(false),
          incompleteLoads(0) {}
};

struct Request {
    int tile;
    int lod;
    bool details;
    bool drive; // Only the ground for the car.
};

struct Result {
    int tile;
    int lod;
    bool details;
    Mesh* mesh;
    vegetation::Data* plants;
    models::Data* structures;
    models::Data* roadsData;
    GroundData* groundData;

    bool drive;
    car::Ground* driveGround;
};

// The ground near the car. The drawn geometry can't be used for it, because
// it is in graphics memory.
struct DriveTile {
    car::Ground* ground; // Null while loading, or if it cannot be loaded.
    int lod;             // The one asked for last.
};
std::map<int, DriveTile> driveTiles;

models::Layer buildings(models::BUILDINGS);
models::Layer roads(models::ROADS);

std::vector<GroundMaterial> groundMaterials;
std::map<std::string, std::string> groundFiles;
bool groundEnabled = false;

// Window and OpenGL objects.
HWND windowHandle = 0;
HDC deviceContext = 0;
HGLRC renderingContext = 0;
GLuint fontBase = 0;
std::string windowTitle = "Historyviewer";
std::string logoFile; // Icon file, or empty to use the built-in one.
int fontWidth = 9; // Width of one fixed-pitch character in pixels.

int viewportWidth = 1100;
int viewportHeight = 750;

// Controls.
bool running = true;
bool helpVisible = true;
bool wireframe = false;
bool orbitMode = false;
bool settingsVisible = false;
bool fullScreen = false;
int screenMode = 0; // Full screen mode in use, not the one in the menu.
int selectedSetting = 0;

bool rightDragging = false;
bool mouseCaptured = false;

bool keys[256] = { false };

// Camera.
Vec camera;
Vec target;
double yaw = 0;
double pitch = -0.5;
double orbitDistance = 100;
double movementSpeed = 80;
const double MOUSE_SENSITIVITY = 0.003; // Radians for each pixel.

// Terrain index and shared map origin.
std::vector<Tile> tiles;
std::string terrainFolder;
bool exactTerrain = false; // The first level of the tiles is a mesh.

double originX = 0;
double originY = 0;
double originZ = 0;

// Streaming, set from the graphics settings.
double loadRadius = 650;
double unloadRadius = 850;
double farPlane = 2000;
double detailDistance = 300;
size_t memoryBudget = 96 * 1024 * 1024;
int lodBias = 1;
double cacheFullDistance = 1e100; // Farthest distance the cache has room for.

// Terrain frame statistics.
int drawnTiles = 0;
unsigned long drawnTriangles = 0;
double fps = 0;

// Background worker state.
CRITICAL_SECTION loaderLock;
HANDLE loaderEvent = 0;
HANDLE loaderThread = 0;
volatile LONG loaderStop = 0;

std::vector<Request> requests;
std::vector<Result> results;

bool loaderShouldStop() {
    return InterlockedCompareExchange(&loaderStop, 0, 0) != 0;
}

// ---------------------------------------------------------------------------
// Terrain-file loading
// ---------------------------------------------------------------------------

bool readUInt(std::ifstream& file, unsigned int& value) {
    return readBytes(file, &value, 4);
}

bool initializeGroundMaterials(const std::string& folder) {
    std::ifstream file((folder + "\\ground_materials.txt").c_str());
    if (!file) return false;

    std::string line;
    if (!readLine(file, line)
        || (line != "GROUND_MATERIALS_V1" && line != "GROUND_MATERIALS_V2"))
        return false;
    const bool hasSizes = line == "GROUND_MATERIALS_V2";

    unsigned int count = 0;
    if (!(file >> count) || count == 0 || count > 256)
        return false;
    std::getline(file, line);

    for (unsigned int i = 0; i < count; ++i) {
        GroundMaterial material;
        std::string relative;
        if (!(file >> material.id >> relative))
            return false;
        material.metres = 20;
        if (hasSizes && (!(file >> material.metres) || material.metres <= 0))
            return false;
        material.texture = common::loadTexture(
            common::joinPath(folder, relative),
            common::TEXTURE_REPEATING
        );
        if (!material.texture)
            return false;
        groundMaterials.push_back(material);
    }
    return true;
}

bool initializeGroundIndex(const std::string& folder) {
    std::ifstream file((folder + "\\ground_index.txt").c_str());
    if (!file) return false;
    std::string magic;
    if (!readLine(file, magic) || magic != "GROUND_INDEX_V1")
        return false;

    unsigned int count = 0;
    if (!(file >> count) || count > 100000)
        return false;
    for (unsigned int i = 0; i < count; ++i) {
        std::string terrain;
        std::string relative;
        if (!(file >> terrain >> relative))
            return false;
        groundFiles[common::fileKey(terrain)] =
            common::joinPath(folder, relative);
    }

    return true;
}

void shutdownGround() {
    for (size_t i = 0; i < groundMaterials.size(); ++i)
        common::deleteTexture(groundMaterials[i].texture);
    groundMaterials.clear();
    groundFiles.clear();
    groundEnabled = false;
}

GroundData* loadGround(const std::string& filename) {
    if (filename.empty()) return 0;
    std::ifstream file(filename.c_str(), std::ios::binary);
    if (!file) return 0;
    char magic[4];
    unsigned int columns, rows;
    float resolution;
    if (!readBytes(file, magic, 4)
        || std::string(magic, 4) != "LCM1"
        || !readUInt(file, columns)
        || !readUInt(file, rows)
        || !readBytes(file, &resolution, sizeof(resolution))
        || columns == 0 || rows == 0
        || columns > 4096 || rows > 4096
        || resolution <= 0)
        return 0;

    GroundData* data = new GroundData;
    data->columns = columns;
    data->rows = rows;
    data->resolution = resolution;
    data->materials.resize((size_t)columns * rows);
    if (!readBytes(
        file, &data->materials[0],
        data->materials.size() * sizeof(unsigned short)
    )) {
        delete data;
        return 0;
    }
    return data;
}

// Put the triangles with the same ground texture next to each other.
void buildGroundGroups(
    Mesh* mesh,
    GroundData* ground,
    const Tile& tile
) {
    if (!mesh || !ground || ground->materials.empty())
        return;

    const size_t triangleCount = mesh->indices.size() / 3;
    std::vector<unsigned int> triangleMaterials(triangleCount);
    std::map<unsigned int, unsigned int> next; // Material -> next index.

    for (size_t triangle = 0; triangle < triangleCount; ++triangle) {
        const unsigned int* corners = &mesh->indices[triangle * 3];
        const Vertex& a = mesh->vertices[corners[0]];
        const Vertex& b = mesh->vertices[corners[1]];
        const Vertex& c = mesh->vertices[corners[2]];
        double x = ((double)a.x + b.x + c.x) / 3.0;
        double south = ((double)a.z + b.z + c.z) / 3.0;
        double worldY = tile.ymax - south;
        int column = (int)std::floor(x / ground->resolution);
        int row = (int)std::floor(
            (worldY - tile.ymin) / ground->resolution
        );

        unsigned int material = NO_GROUND_TEXTURE;
        if (column >= 0 && row >= 0
            && column < (int)ground->columns
            && row < (int)ground->rows) {
            material =
                ground->materials[(size_t)row * ground->columns + column];
            if (material >= groundMaterials.size())
                material = NO_GROUND_TEXTURE;
        }

        triangleMaterials[triangle] = material;
        next[material] += 3;
    }

    unsigned int first = 0;
    std::map<unsigned int, unsigned int>::iterator item;
    for (item = next.begin(); item != next.end(); ++item) {
        Mesh::MaterialGroup group;
        group.material = item->first;
        group.first = first;
        group.count = item->second;
        mesh->materialGroups.push_back(group);
        item->second = first;
        first += group.count;
    }

    std::vector<unsigned int> sorted(mesh->indices.size());
    for (size_t triangle = 0; triangle < triangleCount; ++triangle) {
        unsigned int& position = next[triangleMaterials[triangle]];
        for (int corner = 0; corner < 3; ++corner)
            sorted[position++] = mesh->indices[triangle * 3 + corner];
    }
    mesh->indices.swap(sorted);

    std::vector<unsigned short>().swap(ground->materials);
}

// Choose the index size after the triangles are in their final order.
void finishIndices(Mesh* mesh) {
    mesh->indexCount = (unsigned int)mesh->indices.size();
    mesh->usesShortIndices = mesh->vertices.size() <= 65536;

    if (mesh->usesShortIndices) {
        mesh->shortIndices.assign(
            mesh->indices.begin(), mesh->indices.end()
        );
        std::vector<unsigned int>().swap(mesh->indices);
    }
}

// Read the mesh in the beginning of a TRN2 file, or skip it if mesh is null.
bool readTerrainMesh(std::ifstream& file, Mesh* mesh) {
    unsigned int vertexCount, indexCount;

    if (!readUInt(file, vertexCount) || !readUInt(file, indexCount)
        || vertexCount == 0 || vertexCount > 1000000
        || indexCount == 0 || indexCount > 6000000
        || indexCount % 3 != 0) {
        return false;
    }

    if (!mesh) {
        file.seekg(
            (std::streamoff)vertexCount * sizeof(Vertex)
                + (std::streamoff)indexCount * 4,
            std::ios::cur
        );
        return !!file;
    }

    mesh->vertices.resize(vertexCount);
    mesh->indices.resize(indexCount);

    if (!readBytes(file, &mesh->vertices[0], vertexCount * sizeof(Vertex))
        || !readBytes(file, &mesh->indices[0], indexCount * 4)) {
        return false;
    }

    for (unsigned int i = 0; i < vertexCount; ++i) {
        const float* values = &mesh->vertices[i].x;
        for (int k = 0; k < 6; ++k) {
            if (!finiteFloat(values[k]))
                return false;
        }
        mesh->vertices[i].y -= (float)originZ;
    }

    for (unsigned int i = 0; i < indexCount; ++i) {
        if (mesh->indices[i] >= vertexCount)
            return false;
    }

    return true;
}

// Read one selected terrain LOD on the background thread. TRN1 files have
// only height grids. In TRN2 files the first level is a mesh.
Mesh* loadTerrain(const std::string& filename, int requestedLOD) {
    if (loaderShouldStop()) return 0;

    std::ifstream file(filename.c_str(), std::ios::binary);
    if (!file) return 0;

    char magic[4];
    unsigned int levels;
    double bounds[4];
    float elevationBounds[2];

    if (!readBytes(file, magic, 4)
        || (std::string(magic, 4) != "TRN1"
            && std::string(magic, 4) != "TRN2")
        || !readUInt(file, levels)
        || levels < 1 || levels > 10
        || !readBytes(file, bounds, sizeof(bounds))
        || !readBytes(
            file, elevationBounds, sizeof(elevationBounds)
        )) {
        return 0;
    }

    if (loaderShouldStop()) return 0;

    int selected = std::max(
        0, std::min(requestedLOD, (int)levels - 1)
    );

    const bool startsWithMesh = magic[3] == '2';

    for (unsigned int level = 0; level < levels; ++level) {
        if (loaderShouldStop()) return 0;

        if (level == 0 && startsWithMesh) {
            Mesh* mesh = selected == 0 ? new Mesh : 0;
            if (!readTerrainMesh(file, mesh)) {
                delete mesh;
                return 0;
            }
            if (mesh)
                return mesh;
            continue;
        }

        unsigned int columns, rows;

        if (!readUInt(file, columns) || !readUInt(file, rows))
            return 0;

        if (columns < 2 || rows < 2
            || columns > 4096 || rows > 4096) {
            return 0;
        }

        size_t haloCount =
            (size_t)(columns + 2) * (rows + 2);

        size_t bytes =
            ((size_t)columns + rows + haloCount) * sizeof(float);

        if ((int)level != selected) {
            file.seekg((std::streamoff)bytes, std::ios::cur);
            if (!file) return 0;
            continue;
        }

        std::vector<float> east(columns);
        std::vector<float> south(rows);
        std::vector<float> heights(haloCount);

        if (!readBytes(
            file, &east[0], columns * sizeof(float)
        )) return 0;

        if (loaderShouldStop()) return 0;

        if (!readBytes(
            file, &south[0], rows * sizeof(float)
        )) return 0;

        if (loaderShouldStop()) return 0;

        if (!readBytes(
            file, &heights[0], haloCount * sizeof(float)
        )) return 0;

        if (loaderShouldStop()) return 0;

        double baseSpacing =
            east[columns - 1] / (columns - 1);

        if (columns > 2)
            baseSpacing = east[1] - east[0];

        if (baseSpacing <= 0) return 0;

        Mesh* mesh = new Mesh;
        mesh->vertices.resize((size_t)columns * rows);

        for (unsigned int r = 0; r < rows; ++r) {
            if (loaderShouldStop()) {
                delete mesh;
                return 0;
            }

            for (unsigned int c = 0; c < columns; ++c) {
                size_t index = (size_t)r * columns + c;
                size_t h =
                    (size_t)(r + 1) * (columns + 2) + c + 1;

                float height = heights[h];
                Vertex& vertex = mesh->vertices[index];

                vertex.x = east[c];
                vertex.y = finiteFloat(height)
                    ? (float)(height - originZ)
                    : 0;
                vertex.z = south[r];

                float left = heights[h - 1];
                float right = heights[h + 1];
                float north = heights[h - (columns + 2)];
                float southHeight =
                    heights[h + (columns + 2)];

                double dx =
                    (c == 0
                        ? baseSpacing
                        : east[c] - east[c - 1])
                    + (c + 1 == columns
                        ? baseSpacing
                        : east[c + 1] - east[c]);

                double dz =
                    (r == 0
                        ? baseSpacing
                        : south[r] - south[r - 1])
                    + (r + 1 == rows
                        ? baseSpacing
                        : south[r + 1] - south[r]);

                Vec normal(0, 1, 0);

                if (dx > 0 && dz > 0
                    && finiteFloat(left)
                    && finiteFloat(right)
                    && finiteFloat(north)
                    && finiteFloat(southHeight)) {
                    normal = unit(Vec(
                        -(right - left) / dx,
                        1,
                        -(southHeight - north) / dz
                    ));
                }

                vertex.nx = (float)normal.x;
                vertex.ny = (float)normal.y;
                vertex.nz = (float)normal.z;
            }
        }

        if (loaderShouldStop()) {
            delete mesh;
            return 0;
        }

        mesh->indices.reserve(
            (size_t)(columns - 1) * (rows - 1) * 6
        );

        for (unsigned int r = 0; r + 1 < rows; ++r) {
            if (loaderShouldStop()) {
                delete mesh;
                return 0;
            }

            for (unsigned int c = 0; c + 1 < columns; ++c) {
                unsigned int a = r * columns + c;
                unsigned int b = a + 1;
                unsigned int d =
                    (r + 1) * columns + c + 1;
                unsigned int e = d - 1;

                unsigned int candidates[6] = {
                    a, e, b,
                    b, e, d
                };

                for (int triangle = 0; triangle < 2; ++triangle) {
                    bool valid = true;

                    for (int k = 0; k < 3; ++k) {
                        unsigned int vertexIndex =
                            candidates[triangle * 3 + k];

                        unsigned int rr =
                            vertexIndex / columns;
                        unsigned int cc =
                            vertexIndex % columns;

                        size_t hi =
                            (size_t)(rr + 1) * (columns + 2)
                            + cc + 1;

                        if (!finiteFloat(heights[hi]))
                            valid = false;
                    }

                    if (valid) {
                        for (int k = 0; k < 3; ++k) {
                            mesh->indices.push_back(
                                candidates[triangle * 3 + k]
                            );
                        }
                    }
                }
            }
        }

        if (loaderShouldStop() || mesh->indices.empty()) {
            delete mesh;
            return 0;
        }

        return mesh;
    }

    return 0;
}

// Read all terrain tile metadata. Geometry is loaded later.
bool loadIndex(const std::string& folder) {
    std::ifstream file(
        (folder + "\\terrain_index.txt").c_str()
    );
    if (!file) return false;

    std::string magic;
    std::getline(file, magic);

    if (!magic.empty()
        && magic[magic.size() - 1] == '\r') {
        magic.erase(magic.size() - 1);
    }

    exactTerrain = magic == "TERRAIN_INDEX_V2";
    if (!exactTerrain && magic != "TERRAIN_INDEX_V1")
        return false;

    unsigned int count;

    if (!(file >> originX >> originY >> originZ >> count)
        || count == 0 || count > 100000) {
        return false;
    }

    tiles.reserve(count);

    for (unsigned int i = 0; i < count; ++i) {
        Tile tile;
        std::string relative;

        if (!(file >> relative
             >> tile.xmin >> tile.ymin
             >> tile.xmax >> tile.ymax
             >> tile.zmin >> tile.zmax)) {
            return false;
        }

        std::replace(
            relative.begin(), relative.end(), '/', '\\'
        );
        tile.filename = folder + "\\" + relative;

        if (tile.xmax <= tile.xmin
            || tile.ymax <= tile.ymin) {
            return false;
        }

        tiles.push_back(tile);
    }

    return true;
}

// ---------------------------------------------------------------------------
// Background loading
// ---------------------------------------------------------------------------

// Read the terrain and the roads of a tile for the car.
car::Ground* loadDriveGround(const Tile& tile, int lod) {
    Mesh* mesh = loadTerrain(tile.filename, lod);
    if (!mesh)
        return 0;

    car::Ground* ground = new car::Ground(
        tile.xmax - tile.xmin, tile.ymax - tile.ymin
    );

    for (size_t i = 0; i + 2 < mesh->indices.size(); i += 3) {
        ground->add(
            &mesh->vertices[mesh->indices[i]].x,
            &mesh->vertices[mesh->indices[i + 1]].x,
            &mesh->vertices[mesh->indices[i + 2]].x
        );
    }
    delete mesh;

    models::Data* data =
        roads.load(tile.roadFilename, false, loaderShouldStop);

    for (size_t i = 0; data && i < data->items.size(); ++i) {
        const models::Item& item = data->items[i];
        const float offset[3] = {
            (float)(item.easting - tile.xmin),
            (float)(item.elevation - originZ),
            (float)(tile.ymax - item.northing)
        };

        for (unsigned int j = 0; j < item.groupCount; ++j) {
            const models::Group& group = data->groups[item.firstGroup + j];
            if (!roads.drivable(group.material))
                continue;

            for (unsigned int k = 0; k < group.count; k += 3) {
                float corners[3][3];
                for (int corner = 0; corner < 3; ++corner) {
                    const models::Vertex& vertex =
                        data->vertices[group.first + k + corner];
                    corners[corner][0] = vertex.x + offset[0];
                    corners[corner][1] = vertex.y + offset[1];
                    corners[corner][2] = vertex.z + offset[2];
                }
                ground->add(corners[0], corners[1], corners[2]);
            }
        }
    }
    delete data;

    ground->finish();
    return ground;
}

// Load terrain plus any vegetation/buildings mapped to that terrain tile.
// A missing building mapping is normal for the 100-building sample.
DWORD WINAPI loaderMain(void*) {
    while (!loaderShouldStop()) {
        WaitForSingleObject(loaderEvent, 100);

        if (loaderShouldStop())
            break;

        Request request;
        bool available = false;

        EnterCriticalSection(&loaderLock);

        if (!requests.empty()) {
            request = requests.front();
            requests.erase(requests.begin());
            available = true;
        }

        LeaveCriticalSection(&loaderLock);

        if (!available)
            continue;

        if (request.drive) {
            Result result = Result();
            result.tile = request.tile;
            result.lod = request.lod;
            result.drive = true;
            result.driveGround =
                loadDriveGround(tiles[request.tile], request.lod);

            EnterCriticalSection(&loaderLock);
            results.push_back(result);
            LeaveCriticalSection(&loaderLock);
            continue;
        }

        Mesh* mesh = loadTerrain(
            tiles[request.tile].filename,
            request.lod
        );

        vegetation::Data* plants = 0;
        models::Data* structures = 0;
        models::Data* roadsData = 0;
        GroundData* groundData = 0;

        if (mesh && !loaderShouldStop()) {
            plants = vegetation::load(
                tiles[request.tile].vegetationFilename,
                loaderShouldStop
            );
        }

        if (mesh && !loaderShouldStop()) {
            structures = buildings.load(
                tiles[request.tile].buildingFilename,
                request.details,
                loaderShouldStop
            );
        }

        if (mesh && !loaderShouldStop()) {
            roadsData = roads.load(
                tiles[request.tile].roadFilename,
                request.details,
                loaderShouldStop
            );
        }
        if (mesh && !loaderShouldStop()) {
            groundData = loadGround(
                tiles[request.tile].groundFilename
            );
            buildGroundGroups(mesh, groundData, tiles[request.tile]);
            finishIndices(mesh);
        }

        if (loaderShouldStop()) {
            delete mesh;
            delete plants;
            delete structures;
            delete roadsData;
            delete groundData;
            break;
        }

        Result result = Result();
        result.tile = request.tile;
        result.lod = request.lod;
        result.details = request.details;
        result.mesh = mesh;
        result.plants = plants;
        result.structures = structures;
        result.roadsData = roadsData;
        result.groundData = groundData;


        EnterCriticalSection(&loaderLock);
        results.push_back(result);
        LeaveCriticalSection(&loaderLock);
    }

    return 0;
}

// Horizontal distance from a point to a terrain tile's rectangle.
double tileDistance(const Tile& tile, double x, double z) {
    double x0 = tile.xmin - originX;
    double x1 = tile.xmax - originX;
    double z0 = originY - tile.ymax;
    double z1 = originY - tile.ymin;

    double dx = std::max(
        x0 - x,
        std::max(0.0, x - x1)
    );
    double dz = std::max(
        z0 - z,
        std::max(0.0, z - z1)
    );

    return std::sqrt(dx*dx + dz*dz);
}

double tileDistance(const Tile& tile) {
    return tileDistance(tile, camera.x, camera.z);
}

// Keep the ground around the car loaded, before the tiles that are drawn.
void updateDriveTiles() {
    const double loadDistance = 60;
    const double dropDistance = 120;

    std::map<int, DriveTile>::iterator item = driveTiles.begin();
    while (item != driveTiles.end()) {
        if (!car::driving
            || tileDistance(tiles[item->first], car::x, car::z)
                > dropDistance) {
            delete item->second.ground;
            driveTiles.erase(item++);
        } else {
            ++item;
        }
    }

    if (!car::driving)
        return;

    // The same level as is drawn next to the camera.
    const int lod = exactTerrain ? std::max(0, lodBias - 2) : lodBias;

    for (size_t i = 0; i < tiles.size(); ++i) {
        const double distance = tileDistance(tiles[i], car::x, car::z);
        if (distance > loadDistance)
            continue;

        item = driveTiles.find((int)i);
        if (item != driveTiles.end() && item->second.lod == lod)
            continue;

        if (item == driveTiles.end()) {
            DriveTile added = { 0, lod };
            driveTiles[(int)i] = added;
        } else {
            item->second.lod = lod;
        }

        Request request = { (int)i, lod, false, true };
        EnterCriticalSection(&loaderLock);
        // The tile under the car first.
        requests.insert(
            distance > 0 ? requests.end() : requests.begin(), request
        );
        LeaveCriticalSection(&loaderLock);
        SetEvent(loaderEvent);
    }
}

// Looks down from a little above y, so that a car can be both on a bridge
// and under it.
bool groundHeight(double x, double y, double z, double& result) {
    std::map<int, DriveTile>::const_iterator item;
    for (item = driveTiles.begin(); item != driveTiles.end(); ++item) {
        const Tile& tile = tiles[item->first];
        if (item->second.ground
            && tileDistance(tile, x, z) == 0
            && item->second.ground->height(
                x - (tile.xmin - originX),
                z - (originY - tile.ymax),
                y + 1.5,
                result
            )) {
            return true;
        }
    }
    return false;
}

// True when every data file indexed for this terrain tile is loaded.
bool tileComplete(const Tile& tile) {
    return tile.mesh
        && (!groundEnabled || tile.groundFilename.empty() || tile.groundData)
        && (tile.vegetationFilename.empty() || tile.plants)
        && (tile.buildingFilename.empty() || tile.structures)
        && (tile.roadFilename.empty() || tile.roadsData);
}

// An unreadable data file is retried a few times. After that the tile is
// shown without it, instead of staying invisible and reloading forever.
const int maximumIncompleteLoads = 3;

// A terrain tile is visible only as one atomic scene unit.
bool tileReady(const Tile& tile) {
    return tile.mesh
        && (tileComplete(tile)
            || tile.incompleteLoads >= maximumIncompleteLoads);
}

// Approximate CPU memory occupied by resident terrain, plants and buildings.
size_t cacheBytes() {
    size_t bytes = 0;

    for (size_t i = 0; i < tiles.size(); ++i) {
        if (tiles[i].mesh)
            bytes += tiles[i].mesh->bytes();

        if (tiles[i].plants)
            bytes += tiles[i].plants->bytes();

        if (tiles[i].structures)
            bytes += tiles[i].structures->bytes();

        if (tiles[i].roadsData)
            bytes += tiles[i].roadsData->bytes();
        if (tiles[i].groundData)
            bytes += sizeof(GroundData)
                + tiles[i].groundData->materials.capacity()
                    * sizeof(unsigned short);
    }

    return bytes;
}

// Take ownership of completed worker data and maintain the residency cache.
void updateStreaming() {
    std::vector<Result> completed;

    EnterCriticalSection(&loaderLock);
    completed.swap(results);
    LeaveCriticalSection(&loaderLock);

    for (size_t i = 0; i < completed.size(); ++i) {
        Result& result = completed[i];
        Tile& tile = tiles[result.tile];

        if (result.drive) {
            std::map<int, DriveTile>::iterator found =
                driveTiles.find(result.tile);
            if (found != driveTiles.end()
                && found->second.lod == result.lod) {
                delete found->second.ground;
                found->second.ground = result.driveGround;
            } else {
                delete result.driveGround;
            }
            continue;
        }

        tile.pending = false;

        if (!result.mesh) {
            delete result.plants;
            delete result.structures;
            delete result.roadsData;
            delete result.groundData;

            tile.failed = true;
            continue;
        }

        if (tileDistance(tile) > unloadRadius) {
            delete result.mesh;
            delete result.plants;
            delete result.structures;
            delete result.roadsData;
            delete result.groundData;
            continue;
        }

        delete tile.mesh;
        delete tile.plants;
        delete tile.structures;
        delete tile.roadsData;
        delete tile.groundData;

        tile.mesh = result.mesh;
        tile.plants = result.plants;
        tile.structures = result.structures;
        tile.roadsData = result.roadsData;
        tile.groundData = result.groundData;

        tile.mesh->upload();
        if (tile.structures)
            tile.structures->upload();
        if (tile.roadsData)
            tile.roadsData->upload();

        tile.loadedLOD = result.lod;
        tile.loadedDetails = result.details;

        if (tileComplete(tile))
            tile.incompleteLoads = 0;
        else if (tile.incompleteLoads < maximumIncompleteLoads)
            ++tile.incompleteLoads;
    }

    // Evict terrain and its associated data together.
    for (size_t i = 0; i < tiles.size(); ++i) {
        Tile& tile = tiles[i];

        if (tileDistance(tile) > unloadRadius) {
            delete tile.mesh;
            delete tile.plants;
            delete tile.structures;
            delete tile.roadsData;
            delete tile.groundData;

            tile.mesh = 0;
            tile.plants = 0;
            tile.structures = 0;
            tile.roadsData = 0;
            tile.groundData = 0;
            tile.loadedLOD = -1;
        }
    }

    size_t bytes = cacheBytes();

    if (bytes < memoryBudget / 4 * 3)
        cacheFullDistance = 1e100;

    // Keep your existing cache budget, evicting farthest data first.
    while (bytes > memoryBudget) {
        int farthest = -1;
        double farthestDistance = -1;

        for (size_t i = 0; i < tiles.size(); ++i) {
            if (tiles[i].mesh
                || tiles[i].plants
                || tiles[i].structures
                || tiles[i].roadsData
                || tiles[i].groundData) {
                double distance = tileDistance(tiles[i]);

                if (distance > farthestDistance) {
                    farthestDistance = distance;
                    farthest = (int)i;
                }
            }
        }

        if (farthest < 0)
            break;

        cacheFullDistance = farthestDistance;

        Tile& tile = tiles[farthest];

        if (tile.mesh)
            bytes -= tile.mesh->bytes();

        if (tile.plants)
            bytes -= tile.plants->bytes();

        if (tile.structures)
            bytes -= tile.structures->bytes();

        if (tile.roadsData)
            bytes -= tile.roadsData->bytes();
        if (tile.groundData)
            bytes -= sizeof(GroundData)
                + tile.groundData->materials.capacity()
                    * sizeof(unsigned short);

        delete tile.mesh;
        delete tile.plants;
        delete tile.structures;
        delete tile.roadsData;
        delete tile.groundData;

        tile.mesh = 0;
        tile.plants = 0;
        tile.structures = 0;
        tile.roadsData = 0;
        tile.groundData = 0;
        tile.loadedLOD = -1;
    }

    int best = -1;
    double bestDistance = 1e100;

    for (size_t i = 0; i < tiles.size(); ++i) {
        Tile& tile = tiles[i];
        double distance = tileDistance(tile);

        int lod = lodBias;
        if (distance > 200) ++lod;
        if (distance > 450) ++lod;
        if (distance > 800) ++lod;
        lod = std::min(lod, 4);

        // Height grids do not follow the edges of roads, which would show
        // next to the camera.
        if (exactTerrain && distance < 75)
            lod = std::max(0, lodBias - 2);

        tile.wantedLOD = lod;

        // Small parts are loaded a little before they come into view, and
        // dropped only well after. Older data has none.
        tile.wantedDetails = !exactTerrain
            || distance < detailDistance
                + (tile.mesh && tile.loadedDetails ? 150 : 50);

        bool needs =
            !tile.mesh
            || tile.loadedLOD != lod
            || tile.loadedDetails != tile.wantedDetails
            || !tileReady(tile);

        // Tiles beyond the distance where the cache filled up would only be
        // evicted again as soon as they had been loaded.
        if (!tile.mesh && distance >= cacheFullDistance)
            continue;

        if (distance <= loadRadius
            && needs
            && !tile.pending
            && !tile.failed
            && distance < bestDistance) {
            bestDistance = distance;
            best = (int)i;
        }
    }

    EnterCriticalSection(&loaderLock);

    int pendingCount = 0;

    for (size_t i = 0; i < tiles.size(); ++i) {
        if (tiles[i].pending)
            ++pendingCount;
    }

    // Continue using the existing one-worker, short-queue approach.
    if (best >= 0 && pendingCount < 2) {
        Request request;
        request.tile = best;
        request.lod = tiles[best].wantedLOD;
        request.details = tiles[best].wantedDetails;
        request.drive = false;

        tiles[best].pending = true;
        requests.push_back(request);
        SetEvent(loaderEvent);
    }

    LeaveCriticalSection(&loaderLock);
}

// ---------------------------------------------------------------------------
// Camera
// ---------------------------------------------------------------------------

Vec forwardVector() {
    return Vec(
        std::sin(yaw) * std::cos(pitch),
        std::sin(pitch),
        -std::cos(yaw) * std::cos(pitch)
    );
}

void updateOrbitCamera() {
    camera = target - forwardVector() * orbitDistance;
}

// Start in flight mode, low over the middle of the area.
void placeStartCamera() {
    double xmin = tiles[0].xmin;
    double xmax = tiles[0].xmax;
    double ymin = tiles[0].ymin;
    double ymax = tiles[0].ymax;

    for (size_t i = 1; i < tiles.size(); ++i) {
        xmin = std::min(xmin, tiles[i].xmin);
        xmax = std::max(xmax, tiles[i].xmax);
        ymin = std::min(ymin, tiles[i].ymin);
        ymax = std::max(ymax, tiles[i].ymax);
    }

    camera.x = (xmin + xmax) * 0.5 - originX;
    camera.z = originY - (ymin + ymax) * 0.5;

    // The middle may be outside all tiles, so take the nearest one.
    size_t nearest = 0;
    for (size_t i = 1; i < tiles.size(); ++i) {
        if (tileDistance(tiles[i]) < tileDistance(tiles[nearest]))
            nearest = i;
    }
    if (tileDistance(tiles[nearest]) > 0) {
        camera.x =
            (tiles[nearest].xmin + tiles[nearest].xmax) * 0.5 - originX;
        camera.z =
            originY - (tiles[nearest].ymin + tiles[nearest].ymax) * 0.5;
    }

    camera.y = tiles[nearest].zmax - originZ + 40;
    yaw = 0;
    pitch = -0.3;
}

// ---------------------------------------------------------------------------
// Mouse
// ---------------------------------------------------------------------------

// While the mouse is captured, it is hidden and stays in the window, and
// moving it turns the camera without a button.

POINT windowCentre() {
    POINT centre = { viewportWidth / 2, viewportHeight / 2 };
    return centre;
}

void releaseMouse() {
    if (!mouseCaptured)
        return;
    mouseCaptured = false;
    ClipCursor(0);
    ShowCursor(TRUE);
}

void captureMouse() {
    RECT area;
    GetClientRect(windowHandle, &area);
    MapWindowPoints(windowHandle, 0, (POINT*)&area, 2);
    ClipCursor(&area);

    POINT centre = windowCentre();
    ClientToScreen(windowHandle, &centre);
    SetCursorPos(centre.x, centre.y);

    if (!mouseCaptured) {
        mouseCaptured = true;
        ShowCursor(FALSE);
    }
}

// The menu and other programs get the mouse. It is taken back only after
// the button is up, so that the title bar can still be used.
void updateMouseCapture() {
    const bool wanted = !settingsVisible
        && GetForegroundWindow() == windowHandle
        && !IsIconic(windowHandle);

    if (!wanted)
        releaseMouse();
    else if (!mouseCaptured && !(GetAsyncKeyState(VK_LBUTTON) & 0x8000))
        captureMouse();
}

void showMessage(const char* message, const char* title) {
    releaseMouse();
    MessageBoxA(
        windowHandle, message, title, MB_OK | MB_ICONINFORMATION
    );
}

// Move the camera to a tile in the partial building dataset.
void focusBuildingSample() {
    for (size_t i = 0; i < tiles.size(); ++i) {
        if (tiles[i].buildingFilename.empty())
            continue;

        target = Vec(
            (tiles[i].xmin + tiles[i].xmax) * 0.5
                - originX,
            tiles[i].zmin - originZ + 5.0,
            originY
                - (tiles[i].ymin + tiles[i].ymax) * 0.5
        );

        orbitMode = true;
        orbitDistance = 350;
        yaw = 0;
        pitch = -0.55;
        updateOrbitCamera();
        return;
    }

    showMessage(
        "No building files match the loaded terrain tiles.",
        "Building sample"
    );
}

void switchCamera() {
    if (orbitMode) {
        orbitMode = false;
    } else {
        target = camera
               + forwardVector() * orbitDistance;
        orbitMode = true;
    }
}

// Get out. The camera stays where it is.
void leaveCar() {
    if (!car::driving)
        return;
    car::leave();
    if (orbitMode) {
        orbitDistance = 7;
        target = camera + forwardVector() * orbitDistance;
    }
}

// Put the car on the ground at the camera, or in orbit mode at the point
// that the camera turns around.
void enterCar() {
    const Vec place = orbitMode ? target : camera;

    for (size_t i = 0; i < tiles.size(); ++i) {
        if (tileDistance(tiles[i], place.x, place.z) == 0) {
            car::loadSettings(common::programFolder() + "\\car.ini");
            car::enter(place.x, place.y, place.z, yaw);
            return;
        }
    }

    showMessage("There is no ground here to drive on.", "Car");
}

void updateCar(double dt) {
    const car::Controls controls = {
        keys['W'], keys['S'], keys['A'], keys['D']
    };
    car::update(dt, controls, groundHeight);

    double position[3];
    car::placeCamera(groundHeight, position, yaw, pitch);
    camera = Vec(position[0], position[1], position[2]);
}

void updateCamera(double dt) {
    if (car::driving) {
        updateCar(dt);
        return;
    }

    double speed = movementSpeed * dt;

    if (keys[VK_SHIFT])
        speed *= 4;

    Vec forward = forwardVector();
    Vec right(std::cos(yaw), 0, std::sin(yaw));
    Vec movement;

    if (keys['W'])
        movement = movement + forward * speed;
    if (keys['S'])
        movement = movement - forward * speed;
    if (keys['D'])
        movement = movement + right * speed;
    if (keys['A'])
        movement = movement - right * speed;
    if (keys['E'])
        movement.y += speed;
    if (keys['Q'])
        movement.y -= speed;

    if (orbitMode) {
        target = target + movement;
        updateOrbitCamera();
    } else {
        camera = camera + movement;
    }
}

// ---------------------------------------------------------------------------
// Frustum culling
// ---------------------------------------------------------------------------

// Camera-relative clipping planes shared with vegetation/buildings.
double planes[6][4];

void extractFrustum() {
    double projection[16];
    double view[16];
    double clip[16];

    glGetDoublev(GL_PROJECTION_MATRIX, projection);
    glGetDoublev(GL_MODELVIEW_MATRIX, view);

    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            clip[column*4 + row] = 0;

            for (int k = 0; k < 4; ++k) {
                clip[column*4 + row] +=
                    projection[k*4 + row]
                    * view[column*4 + k];
            }
        }
    }

    for (int p = 0; p < 6; ++p) {
        int axis = p / 2;
        double sign = (p % 2 == 0) ? 1 : -1;

        for (int k = 0; k < 4; ++k) {
            planes[p][k] =
                clip[k*4 + 3]
                + sign * clip[k*4 + axis];
        }

        double length = std::sqrt(
            planes[p][0]*planes[p][0]
            + planes[p][1]*planes[p][1]
            + planes[p][2]*planes[p][2]
        );

        if (length > 0) {
            for (int k = 0; k < 4; ++k)
                planes[p][k] /= length;
        }
    }
}

bool visible(const Tile& tile) {
    const double minimum[3] = {
        tile.xmin - originX - camera.x,
        tile.zmin - originZ - camera.y,
        originY - tile.ymax - camera.z
    };
    const double maximum[3] = {
        tile.xmax - originX - camera.x,
        tile.zmax - originZ - camera.y,
        originY - tile.ymin - camera.z
    };

    return common::visibleBox(minimum, maximum, planes);
}

// Take the graphics settings into use. Everything that can change while the
// viewer runs is here.
void applyViewerSettings() {
    const int* value = settings::values;

    loadRadius = value[settings::LOAD_DISTANCE];
    unloadRadius = value[settings::UNLOAD_DISTANCE];
    farPlane = value[settings::VIEW_DISTANCE];
    memoryBudget = (size_t)value[settings::CACHE] * 1024 * 1024;
    lodBias = value[settings::TERRAIN_DETAIL];

    buildings.setMaximumDistance(
        farPlane * value[settings::BUILDING_DISTANCE] / 100
    );
    detailDistance = value[settings::DETAIL_DISTANCE];
    buildings.setDetailDistance(detailDistance);
    roads.setDetailDistance(detailDistance);
    roads.setMaximumDistance(
        farPlane * value[settings::ROAD_DISTANCE] / 100
    );
    vegetation::setRenderSettings(
        value[settings::PLANT_LOD],
        value[settings::PLANT_CARDS],
        value[settings::PLANT_DENSITY],
        farPlane * value[settings::PLANT_DISTANCE] / 100
    );
    vegetation::setBufferLimit(memoryBudget / 4);

    common::setTextureFilter(value[settings::TEXTURE_FILTER]);
    common::setVerticalSync(value[settings::VERTICAL_SYNC] != 0);

    if (loaderThread) {
        SetThreadPriority(
            loaderThread,
            value[settings::LOADING]
                ? THREAD_PRIORITY_NORMAL
                : THREAD_PRIORITY_LOWEST
        );
    }
}

void changeSetting(int direction) {
    if (selectedSetting == settings::EXIT) {
        if (direction > 0)
            running = false;
        return;
    }

    if (selectedSetting == settings::SAVE) {
        if (direction > 0)
            settings::save();
        return;
    }

    if (selectedSetting == settings::LOAD) {
        if (direction > 0 && settings::load())
            applyViewerSettings();
        return;
    }

    settings::change(selectedSetting, direction);
    applyViewerSettings();
}

void closeSettingsMenu() {
    settingsVisible = false;
    selectedSetting = 0;
}

// ---------------------------------------------------------------------------
// Text overlay
// ---------------------------------------------------------------------------

void text(int x, int y, const char* value) {
    glRasterPos2i(x, y);
    glListBase(fontBase);

    glCallLists(
        (GLsizei)std::strlen(value),
        GL_UNSIGNED_BYTE,
        value
    );
}

// Draw one block of text lines on a dark, see-through panel, so that the
// text stays readable on top of the city.
void drawTextPanel(int x, int y, const std::vector<std::string>& lines) {
    const int rowHeight = 20;
    const int padding = 8;
    size_t longest = 0;

    for (size_t i = 0; i < lines.size(); ++i)
        longest = std::max(longest, lines[i].size());

    const int right = x + (int)longest * fontWidth + padding * 2;
    const int bottom = y + (int)lines.size() * rowHeight + padding;

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glColor4f(0.08f, 0.08f, 0.08f, 0.65f);

    glBegin(GL_QUADS);
    glVertex2i(x, y);
    glVertex2i(x, bottom);
    glVertex2i(right, bottom);
    glVertex2i(right, y);
    glEnd();

    glDisable(GL_BLEND);
    glColor3f(1, 1, 1);

    for (size_t i = 0; i < lines.size(); ++i) {
        text(
            x + padding,
            y + 18 + (int)i * rowHeight,
            lines[i].c_str()
        );
    }
}

void drawOverlay() {
    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();

    glOrtho(
        0, viewportWidth,
        viewportHeight, 0,
        -1, 1
    );

    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);

    std::vector<std::string> lines;
    char line[256];

    std::sprintf(
        line,
        "%s | %.0f FPS | %d tiles | %lu terrain triangles | %.1f MB cache",
        car::driving ? "Car" : orbitMode ? "Orbit" : "Flight",
        fps,
        drawnTiles,
        drawnTriangles,
        cacheBytes() / (1024.0 * 1024.0)
    );
    lines.push_back(line);

    if (car::driving) {
        std::sprintf(
            line,
            "C: leave the car  WASD: drive  Mouse: look  Wheel: zoom  |  "
            "%.0f km/h",
            car::speedKmh()
        );
        lines.push_back(line);
    } else if (helpVisible) {
        lines.push_back(
            "Tab: camera  F1: help  F2: wireframe  F3: vegetation  "
            "F4: buildings  F6: roads"
        );
        lines.push_back(
            "WASD: move    Q/E: down/up    Shift: faster    Mouse: look"
        );
        lines.push_back(
            "Flight: wheel changes speed"
        );
        lines.push_back(
            "Orbit: right-drag pan; wheel zoom"
        );
        lines.push_back(
            car::available()
                ? "F5: building sample  C: drive a car  Esc: settings  "
                  "Home: exit"
                : "F5: building sample  Esc: settings  Home: exit"
        );
    }

    std::sprintf(
        line,
        "Vegetation: %s | %lu plants drawn",
        vegetation::enabled ? "on" : "off",
        vegetation::drawnPlants
    );
    lines.push_back(line);

    std::sprintf(
        line,
        "Graphics memory: %.1f MB models | textures %s",
        common::bufferBytes() / (1024.0 * 1024.0),
        common::texturesCompressed() ? "compressed" : "uncompressed"
    );
    lines.push_back(line);

    std::sprintf(
        line,
        "Ground textures: %s",
        groundEnabled && settings::values[settings::GROUND] ? "on" : "off"
    );
    lines.push_back(line);

    std::sprintf(
        line,
        "Buildings: %s | %lu drawn | %lu triangles | %u indexed tiles | %ld load errors",
        buildings.enabled ? "on" : "off",
        buildings.drawnItems,
        buildings.drawnTriangles,
        buildings.indexedTileCount(),
        buildings.failedLoadCount()
    );
    lines.push_back(line);

    std::sprintf(
        line,
        "Roads: %s | %lu drawn | %lu triangles | %u indexed tiles | %ld load errors",
        roads.enabled ? "on" : "off",
        roads.drawnItems,
        roads.drawnTriangles,
        roads.indexedTileCount(),
        roads.failedLoadCount()
    );
    lines.push_back(line);

    drawTextPanel(4, 4, lines);

    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);

    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
}

// Place of the settings menu. A low window shows only a part of the rows,
// around the selected one.
struct MenuLayout {
    int left, top, width;
    int rowHeight;
    int firstRow, rowCount;
    int firstBaseline; // Text position of the first shown row.
};

MenuLayout menuLayout() {
    MenuLayout menu;
    menu.width = 590;
    menu.rowHeight = 22;
    menu.rowCount = std::max(1, std::min(
        (int)settings::COUNT, (viewportHeight - 40 - 80) / menu.rowHeight
    ));
    menu.firstRow = std::max(0, std::min(
        settings::COUNT - menu.rowCount,
        selectedSetting - menu.rowCount / 2
    ));
    menu.left = std::max(20, (viewportWidth - menu.width) / 2);
    menu.top = std::max(
        20, (viewportHeight - 80 - menu.rowCount * menu.rowHeight) / 2
    );
    menu.firstBaseline = menu.top + 80;
    return menu;
}

// Setting under a point of the window, or -1.
int settingAt(int x, int y) {
    const MenuLayout menu = menuLayout();
    const int offset = y - (menu.firstBaseline - 16);

    if (x < menu.left || x > menu.left + menu.width || offset < 0
        || offset >= menu.rowCount * menu.rowHeight) {
        return -1;
    }
    return menu.firstRow + offset / menu.rowHeight;
}

void drawSettingsMenu() {
    if (!settingsVisible) return;

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(0, viewportWidth, viewportHeight, 0, -1, 1);

    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    const MenuLayout menu = menuLayout();
    const int left = menu.left;
    const int top = menu.top;
    const int width = menu.width;
    const int bottom = top + 80 + menu.rowCount * menu.rowHeight;

    glColor4f(0.16f, 0.16f, 0.16f, 0.85f);
    glBegin(GL_QUADS);
    glVertex2i(left, top);
    glVertex2i(left + width, top);
    glVertex2i(left + width, bottom);
    glVertex2i(left, bottom);
    glEnd();

    glColor3f(1, 1, 1);
    glLineWidth(1.0f);
    glBegin(GL_LINE_LOOP);
    glVertex2i(left, top);
    glVertex2i(left + width, top);
    glVertex2i(left + width, bottom);
    glVertex2i(left, bottom);
    glEnd();

    glColor3f(1, 1, 1);
    text(left + 24, top + 32, "Historyviewer settings");
    text(
        left + 24, top + 52,
        "Up/Down select  Left/Right change  Enter use  Esc close"
    );

    for (int row = 0; row < menu.rowCount; ++row) {
        const int i = menu.firstRow + row;
        const std::string line =
            settings::label(i) + std::string(": ") + settings::valueText(i);

        if (i == selectedSetting)
            glColor3f(1.0f, 0.85f, 0.0f);
        else
            glColor3f(1.0f, 1.0f, 1.0f);
        text(
            left + 28,
            menu.firstBaseline + row * menu.rowHeight,
            line.c_str()
        );
    }

    glDisable(GL_BLEND);
    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
}

// ---------------------------------------------------------------------------
// Scene rendering
// ---------------------------------------------------------------------------

// Colour of the background, and of the fog that hides the edge of the view.
const GLfloat BACKGROUND[4] = { 0.25f, 0.32f, 0.40f, 1 };

void useFog(bool on) {
    if (!on || !settings::values[settings::FOG]) {
        glDisable(GL_FOG);
        return;
    }

    glEnable(GL_FOG);
    glFogi(GL_FOG_MODE, GL_LINEAR);
    glFogfv(GL_FOG_COLOR, BACKGROUND);
    glFogf(GL_FOG_START, (GLfloat)(farPlane * 0.7));
    glFogf(GL_FOG_END, (GLfloat)farPlane);
}

// A dome around the camera: the background colour at the horizon, darker
// and bluer above. Below the horizon the plain background remains.
void drawSky(double size) {
    const int sides = 24;
    const int rings = 3;
    const double angles[rings + 1] = { 0, 0.25, 0.7, PI / 2 };
    const GLfloat colours[rings + 1][3] = {
        { BACKGROUND[0], BACKGROUND[1], BACKGROUND[2] },
        { 0.22f, 0.30f, 0.41f },
        { 0.17f, 0.25f, 0.39f },
        { 0.13f, 0.20f, 0.35f }
    };

    glDisable(GL_DEPTH_TEST);
    glDisable(GL_LIGHTING);
    glDisable(GL_CULL_FACE);

    for (int ring = 0; ring < rings; ++ring) {
        glBegin(GL_QUAD_STRIP);
        for (int side = 0; side <= sides; ++side) {
            double direction = 2 * PI * side / sides;
            for (int k = 0; k < 2; ++k) {
                double radius = size * std::cos(angles[ring + k]);
                glColor3fv(colours[ring + k]);
                glVertex3d(
                    radius * std::sin(direction),
                    size * std::sin(angles[ring + k]),
                    radius * std::cos(direction)
                );
            }
        }
        glEnd();
    }

    glEnable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
}

// Repeat the ground texture across the tile. The repeats continue from one
// tile to the next even when the tile is not a multiple of their size.
void useGroundScale(const Tile& tile, double metres) {
    const double east = (tile.xmin - originX) / metres;
    const double south = (originY - tile.ymax) / metres;
    const GLfloat scale = (GLfloat)(1 / metres);
    const GLfloat sPlane[] = {
        scale, 0, 0, (GLfloat)(east - std::floor(east))
    };
    const GLfloat tPlane[] = {
        0, 0, scale, (GLfloat)(south - std::floor(south))
    };
    glTexGenfv(GL_S, GL_OBJECT_PLANE, sPlane);
    glTexGenfv(GL_T, GL_OBJECT_PLANE, tPlane);
}

void plainGroundColour(float brightness) {
    glColor3f(0.65f * brightness, 0.67f * brightness, 0.61f * brightness);
}

// Draw count indices of the terrain mesh, starting from the given one.
void drawTerrain(const Mesh& mesh, unsigned int first, unsigned int count) {
    const char* indices = 0;

    if (mesh.indexBuffer.empty()) {
        indices = mesh.usesShortIndices
            ? (const char*)&mesh.shortIndices[0]
            : (const char*)&mesh.indices[0];
    }

    glDrawElements(
        GL_TRIANGLES,
        (GLsizei)count,
        mesh.usesShortIndices ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
        indices + (size_t)first * (mesh.usesShortIndices ? 2 : 4)
    );
}

// Nearest distance that is drawn. The graphics card can tell surfaces apart
// far away only if nothing close is drawn, so it grows as the camera rises
// above the city. Otherwise roads and ground flicker through each other.
double nearestDistance() {
    if (car::driving)
        return 0.5; // The camera can be close to the car and the ground.

    // Chimneys and masts may reach this far above the ground.
    const double tallest = 120;
    double nearest = farPlane;

    for (size_t i = 0; i < tiles.size(); ++i) {
        const double beside = tileDistance(tiles[i]);
        if (beside >= nearest)
            continue;
        const double above = std::max(
            0.0, camera.y - (tiles[i].zmax - originZ + tallest)
        );
        nearest = std::min(
            nearest, std::sqrt(beside * beside + above * above)
        );
    }

    // The corners of the view are farther away than its middle, where the
    // limit is measured.
    const double wide = (double)viewportWidth / viewportHeight;
    const double half = std::tan(60.0 * PI / 360.0);
    const double corner = std::sqrt(1 + half * half * (1 + wide * wide));
    return std::max(1.0, std::min(nearest / corner, farPlane * 0.2));
}

void render() {
    glViewport(0, 0, viewportWidth, viewportHeight);
    glClearColor(
        BACKGROUND[0], BACKGROUND[1], BACKGROUND[2], BACKGROUND[3]
    );

    glClear(
        GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT
    );

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();

    double nearPlane = nearestDistance();
    double halfHeight =
        nearPlane * std::tan(60.0 * PI / 360.0);
    double halfWidth =
        halfHeight * viewportWidth / viewportHeight;

    glFrustum(
        -halfWidth, halfWidth,
        -halfHeight, halfHeight,
        nearPlane, farPlane
    );

    Vec forward = unit(forwardVector());
    Vec right = unit(
        cross(forward, Vec(0, 1, 0))
    );
    Vec up = cross(right, forward);

    // Rotation only; each renderer supplies camera-relative translation.
    const double rotation[16] = {
        right.x, up.x, -forward.x, 0,
        right.y, up.y, -forward.y, 0,
        right.z, up.z, -forward.z, 0,
        0, 0, 0, 1
    };

    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixd(rotation);
    extractFrustum();

    if (settings::values[settings::SKY])
        drawSky(nearPlane * 4); // Inside the drawn distances.
    useFog(true);

    GLfloat lightPosition[] = {
        -0.4f, 0.8f, 0.3f, 0
    };
    GLfloat diffuse[] = {
        0.85f, 0.85f, 0.80f, 1
    };
    GLfloat ambient[] = {
        0.30f, 0.30f, 0.32f, 1
    };

    glLightfv(GL_LIGHT0, GL_POSITION, lightPosition);
    glLightfv(GL_LIGHT0, GL_DIFFUSE, diffuse);
    glLightModelfv(
        GL_LIGHT_MODEL_AMBIENT, ambient
    );

    // Without lighting the colours are a little darker, as in the shade.
    const bool lighting = settings::values[settings::LIGHTING] != 0;
    const bool groundTextures = settings::values[settings::GROUND] != 0;
    const float brightness = lighting ? 1.0f : 0.8f;

    glEnable(GL_LIGHT0);
    if (lighting)
        glEnable(GL_LIGHTING);
    glEnable(GL_COLOR_MATERIAL);

    glColorMaterial(
        GL_FRONT_AND_BACK,
        GL_AMBIENT_AND_DIFFUSE
    );

    glPolygonMode(
        GL_FRONT_AND_BACK,
        wireframe ? GL_LINE : GL_FILL
    );

    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);

    drawnTiles = 0;
    drawnTriangles = 0;

    glTexGeni(GL_S, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    glTexGeni(GL_T, GL_TEXTURE_GEN_MODE, GL_OBJECT_LINEAR);
    glEnable(GL_TEXTURE_GEN_S);
    glEnable(GL_TEXTURE_GEN_T);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    // Terrain. It is moved a little away in depth, so that roads just above
    // it win far away.
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(1, 2);
    for (size_t i = 0; i < tiles.size(); ++i) {
        Tile& tile = tiles[i];

        if (!tileReady(tile) || !visible(tile))
            continue;

        Mesh& mesh = *tile.mesh;

        glPushMatrix();

        glTranslated(
            tile.xmin - originX - camera.x,
            -camera.y,
            originY - tile.ymax - camera.z
        );

        mesh.vertexBuffer.bind();
        mesh.indexBuffer.bind();
        const char* start = mesh.vertexBuffer.empty()
            ? (const char*)&mesh.vertices[0]
            : 0;
        glVertexPointer(3, GL_FLOAT, sizeof(Vertex), start);
        glNormalPointer(GL_FLOAT, sizeof(Vertex), start + 12);

        const size_t groupCount =
            groundTextures ? mesh.materialGroups.size() : 0;

        for (size_t j = 0; j < groupCount; ++j) {
            const Mesh::MaterialGroup& group = mesh.materialGroups[j];

            if (group.material == NO_GROUND_TEXTURE) {
                glDisable(GL_TEXTURE_2D);
                plainGroundColour(brightness);
            } else {
                glEnable(GL_TEXTURE_2D);
                glBindTexture(
                    GL_TEXTURE_2D,
                    groundMaterials[group.material].texture
                );
                useGroundScale(tile, groundMaterials[group.material].metres);
                glColor3f(brightness, brightness, brightness);
            }
            drawTerrain(mesh, group.first, group.count);
        }

        if (groupCount == 0) {
            glDisable(GL_TEXTURE_2D);
            plainGroundColour(brightness);
            drawTerrain(mesh, 0, mesh.indexCount);
        }

        mesh.vertexBuffer.unbind();
        mesh.indexBuffer.unbind();

        glPopMatrix();

        ++drawnTiles;
        drawnTriangles +=
            (unsigned long)(mesh.indexCount / 3);
    }

    glDisable(GL_POLYGON_OFFSET_FILL);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisableClientState(GL_NORMAL_ARRAY);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    glDisable(GL_TEXTURE_GEN_S);
    glDisable(GL_TEXTURE_GEN_T);
    glDisable(GL_TEXTURE_2D);

    common::View view;
    view.easting = originX + camera.x;
    view.elevation = originZ + camera.y;
    view.northing = originY - camera.z;
    std::memcpy(view.planes, planes, sizeof(view.planes));

    // Roads, buildings and plants have bounds of their own, which may reach
    // outside their terrain tile. Tiles whose ground is not in view are
    // therefore not skipped here.
    roads.begin(wireframe, lighting);
    for (size_t i = 0; i < tiles.size(); ++i) {
        if (tileReady(tiles[i]))
            roads.render(tiles[i].roadsData, view);
    }
    roads.end();

    car::render(camera.x, camera.y, camera.z, wireframe);

    // Opaque buildings must be drawn before alpha-tested plants.
    buildings.begin(wireframe, lighting);
    for (size_t i = 0; i < tiles.size(); ++i) {
        if (tileReady(tiles[i]))
            buildings.render(tiles[i].structures, view);
    }
    buildings.end();

    vegetation::beginFrame();
    for (size_t i = 0; i < tiles.size(); ++i) {
        if (tileReady(tiles[i]))
            vegetation::collect(tiles[i].plants, view);
    }
    vegetation::draw();
    useFog(false);

    if (orbitMode && !car::driving) {
        glDisable(GL_LIGHTING);
        glColor3f(1, 0.5f, 0.1f);

        Vec point = target - camera;
        double size =
            std::max(1.0, orbitDistance * 0.004);

        glBegin(GL_LINES);

        glVertex3d(
            point.x - size, point.y, point.z
        );
        glVertex3d(
            point.x + size, point.y, point.z
        );

        glVertex3d(
            point.x, point.y - size, point.z
        );
        glVertex3d(
            point.x, point.y + size, point.z
        );

        glEnd();
    }

    drawOverlay();
    drawSettingsMenu();
    SwapBuffers(deviceContext);
}

// ---------------------------------------------------------------------------
// Windows input
// ---------------------------------------------------------------------------

// Switch between the chosen full screen mode and the desktop's own mode.
bool useScreenMode(bool chosen) {
    if (!chosen)
        return ChangeDisplaySettingsA(0, 0) == DISP_CHANGE_SUCCESSFUL;

    const settings::DisplayMode& mode =
        settings::displayModes()[screenMode];
    DEVMODEA device;
    ZeroMemory(&device, sizeof(device));
    device.dmSize = sizeof(device);
    device.dmPelsWidth = mode.width;
    device.dmPelsHeight = mode.height;
    device.dmBitsPerPel = mode.bits;
    device.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL;
    return ChangeDisplaySettingsA(&device, CDS_FULLSCREEN)
        == DISP_CHANGE_SUCCESSFUL;
}

LRESULT CALLBACK windowProc(
    HWND hwnd,
    UINT message,
    WPARAM wParam,
    LPARAM lParam
) {
    switch (message) {
    case WM_CLOSE:
        running = false;
        return 0;

    case WM_SIZE:
        viewportWidth =
            std::max(1, (int)LOWORD(lParam));
        viewportHeight =
            std::max(1, (int)HIWORD(lParam));
        if (mouseCaptured)
            captureMouse();
        return 0;

    case WM_MOVE:
        if (mouseCaptured)
            captureMouse();
        return 0;

    case WM_ACTIVATEAPP:
        // Give the screen back while another program is in use.
        if (fullScreen) {
            if (wParam) {
                useScreenMode(true);
                ShowWindow(hwnd, SW_RESTORE);
            } else {
                ShowWindow(hwnd, SW_MINIMIZE);
                useScreenMode(false);
            }
        }
        return 0;

    case WM_KILLFOCUS:
        for (int i = 0; i < 256; ++i)
            keys[i] = false;

        rightDragging = false;
        releaseMouse();
        return 0;

    case WM_KEYDOWN:
        if (wParam == VK_HOME) {
            running = false;
            return 0;
        }

        // The menu does not use these, so moving works while it is open.
        if (wParam == 'W' || wParam == 'A' || wParam == 'S'
            || wParam == 'D' || wParam == 'Q' || wParam == 'E'
            || wParam == VK_SHIFT) {
            keys[wParam] = true;
            return 0;
        }

        if (settingsVisible) {
            const bool repeated = (lParam & (1L << 30)) != 0;

            if (wParam == VK_UP) {
                selectedSetting =
                    (selectedSetting + settings::COUNT - 1)
                    % settings::COUNT;
            } else if (wParam == VK_DOWN) {
                selectedSetting = (selectedSetting + 1) % settings::COUNT;
            } else if (wParam == VK_LEFT) {
                changeSetting(-1);
            } else if (wParam == VK_RIGHT) {
                if (selectedSetting != settings::EXIT)
                    changeSetting(1);
            } else if (wParam == VK_RETURN && !repeated) {
                changeSetting(1);
            } else if (wParam == VK_ESCAPE && !repeated) {
                closeSettingsMenu();
            }
            return 0;
        }

        // Ignore repeats for actions that toggle a state.
        if (!(lParam & (1L << 30))) {
            if (wParam == VK_ESCAPE) {
                settingsVisible = true;
                rightDragging = false;
            }

            if (wParam == VK_F1)
                helpVisible = !helpVisible;

            if (wParam == VK_F2)
                wireframe = !wireframe;

            if (wParam == VK_F3)
                vegetation::enabled =
                    !vegetation::enabled;

            if (wParam == VK_F4)
                buildings.enabled =
                    !buildings.enabled;

            if (wParam == 'C' && car::available()) {
                if (car::driving)
                    leaveCar();
                else
                    enterCar();
            }

            if (wParam == VK_F5 || wParam == VK_TAB)
                leaveCar();

            if (wParam == VK_F5)
                focusBuildingSample();

            if (wParam == VK_F6)
                roads.enabled = !roads.enabled;

            if (wParam == VK_TAB)
                switchCamera();
        }

        return 0;

    case WM_KEYUP:
        if (wParam < 256)
            keys[wParam] = false;
        return 0;

    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        if (settingsVisible) {
            int row = settingAt(
                (short)LOWORD(lParam), (short)HIWORD(lParam)
            );
            if (row >= 0) {
                selectedSetting = row;
                changeSetting(message == WM_LBUTTONDOWN ? 1 : -1);
            }
            return 0;
        }

        if (message == WM_RBUTTONDOWN)
            rightDragging = true;

        return 0;

    case WM_RBUTTONUP:
        rightDragging = false;
        return 0;

    case WM_MOUSEMOVE: {
        if (!mouseCaptured)
            return 0;

        // The movement is measured from the middle of the window, where the
        // mouse is then put back.
        POINT centre = windowCentre();
        int dx = (short)LOWORD(lParam) - centre.x;
        int dy = (short)HIWORD(lParam) - centre.y;
        if (dx == 0 && dy == 0)
            return 0;
        ClientToScreen(hwnd, &centre);
        SetCursorPos(centre.x, centre.y);

        if (car::driving) {
            car::turnCamera(dx, dy);
            return 0;
        }

        if (!orbitMode || !rightDragging) {
            yaw += dx * MOUSE_SENSITIVITY;
            pitch -= dy * MOUSE_SENSITIVITY;
            pitch = std::max(
                -1.50,
                std::min(1.50, pitch)
            );
        } else {
            Vec right(
                std::cos(yaw), 0, std::sin(yaw)
            );
            Vec up = unit(
                cross(right, forwardVector())
            );
            double scale =
                orbitDistance * 0.0015;

            target =
                target
                - right * (dx * scale)
                + up * (dy * scale);
        }

        if (orbitMode)
            updateOrbitCamera();

        return 0;
    }

    case WM_MOUSEWHEEL: {
        double steps =
            (short)HIWORD(wParam) / 120.0;

        if (settingsVisible) {
            selectedSetting = std::max(0, std::min(
                settings::COUNT - 1, selectedSetting - (int)steps
            ));
            return 0;
        }

        if (car::driving) {
            car::zoomCamera(steps);
            return 0;
        }

        if (orbitMode) {
            orbitDistance *= std::pow(
                0.85, steps
            );
            orbitDistance = std::max(
                5.0,
                std::min(5000.0, orbitDistance)
            );
            updateOrbitCamera();
        } else {
            movementSpeed *= std::pow(
                1.2, steps
            );
            movementSpeed = std::max(
                1.0,
                std::min(2000.0, movementSpeed)
            );
        }

        return 0;
    }

    case WM_ERASEBKGND:
        return 1;
    }

    return DefWindowProcA(
        hwnd, message, wParam, lParam
    );
}

// ---------------------------------------------------------------------------
// Startup graphics selector
// ---------------------------------------------------------------------------

int launcherResult = -1; // 1 start, 0 closed, -1 still open.

enum {
    BUTTON_PRESET = 101, // One for each preset.
    BUTTON_CUSTOM = 110,
    BOX_FULL_SCREEN,
    LIST_RESOLUTION
};

LRESULT CALLBACK launcherProc(
    HWND hwnd,
    UINT message,
    WPARAM wParam,
    LPARAM lParam
) {
    if (message == WM_COMMAND) {
        int id = LOWORD(wParam);
        bool preset = id >= BUTTON_PRESET
            && id < BUTTON_PRESET + settings::PRESET_COUNT;

        if (preset || id == BUTTON_CUSTOM) {
            // The file was read when this window opened.
            if (preset) {
                settings::useDefaults();
                settings::usePreset(id - BUTTON_PRESET);
            }

            settings::values[settings::FULL_SCREEN] =
                IsDlgButtonChecked(hwnd, BOX_FULL_SCREEN) == BST_CHECKED;

            LRESULT mode = SendDlgItemMessageA(
                hwnd, LIST_RESOLUTION, CB_GETCURSEL, 0, 0
            );
            if (mode >= 0)
                settings::values[settings::RESOLUTION] = (int)mode;

            launcherResult = 1;
            DestroyWindow(hwnd);
        }

        return 0;
    }

    if (message == WM_CLOSE) {
        launcherResult = 0;
        DestroyWindow(hwnd);
        return 0;
    }

    return DefWindowProcA(
        hwnd, message, wParam, lParam
    );
}

// Value in the program.ini that was built into the program.
std::string builtInText(const std::string& key) {
    HRSRC found = FindResourceA(0, "PROGRAM_INI", (LPCSTR)RT_RCDATA);
    if (!found)
        return "";

    const char* data = (const char*)LockResource(LoadResource(0, found));
    std::istringstream lines(std::string(data, SizeofResource(0, found)));
    std::string line;

    while (std::getline(lines, line)) {
        const size_t equals = line.find('=');
        if (equals == std::string::npos
            || line.substr(0, line.find_last_not_of(" \t", equals - 1) + 1)
                != key) {
            continue;
        }
        const size_t first = line.find_first_not_of(" \t", equals + 1);
        const size_t last = line.find_last_not_of(" \t\r");
        return first == std::string::npos || last < first
            ? "" : line.substr(first, last - first + 1);
    }
    return "";
}

// Read the name and the logo of the shown city. A file next to the program,
// or in one of the three folders above it, replaces the built-in ones.
void loadProgramInfo() {
    std::string name = builtInText("name");
    std::string folder = common::programFolder();

    for (int i = 0; i < 4; ++i, folder += "\\..") {
        const std::string file = folder + "\\" + programFile;
        if (!common::fileExists(file))
            continue;

        name = common::iniText(file, "Program", "name");
        const std::string logo = common::iniText(file, "Program", "logo");
        if (!logo.empty())
            logoFile = common::joinPath(folder, logo);
        break;
    }

    if (!name.empty())
        windowTitle += " - " + name;
}

// The logo in one size, or null without a logo.
HICON loadLogo(int size) {
    HANDLE logo = 0;
    if (!logoFile.empty()) {
        logo = LoadImageA(
            0, logoFile.c_str(), IMAGE_ICON, size, size, LR_LOADFROMFILE
        );
    }
    if (!logo) {
        logo = LoadImageA(
            GetModuleHandleA(0), MAKEINTRESOURCEA(1), IMAGE_ICON,
            size, size, 0
        );
    }
    return (HICON)logo;
}

void setWindowIcons(HWND window) {
    SendMessageA(
        window, WM_SETICON, ICON_BIG,
        (LPARAM)loadLogo(GetSystemMetrics(SM_CXICON))
    );
    SendMessageA(
        window, WM_SETICON, ICON_SMALL,
        (LPARAM)loadLogo(GetSystemMetrics(SM_CXSMICON))
    );
}

// Add one Windows control to the start window.
HWND addControl(
    HWND parent,
    const char* type,
    const char* label,
    DWORD style,
    int x, int y, int width, int height,
    int id
) {
    return CreateWindowA(
        type, label, WS_CHILD | WS_VISIBLE | style,
        x, y, width, height,
        parent, (HMENU)(INT_PTR)id, GetModuleHandleA(0), 0
    );
}

// Let the user choose the graphics settings. Returns false if they closed
// the window instead.
bool chooseSettings(HINSTANCE instance) {
    settings::useDefaults();
    const bool settingsSaved = settings::load();

    WNDCLASSA wc;
    ZeroMemory(&wc, sizeof(wc));

    wc.lpfnWndProc = launcherProc;
    wc.hInstance = instance;
    wc.lpszClassName = "TerrainLauncher";
    wc.hCursor = LoadCursor(0, IDC_ARROW);
    wc.hbrBackground =
        (HBRUSH)(COLOR_BTNFACE + 1);

    RegisterClassA(&wc);

    HWND launcher = CreateWindowA(
        wc.lpszClassName,
        windowTitle.c_str(),
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
        CW_USEDEFAULT, CW_USEDEFAULT,
        570, 225,
        0, 0, instance, 0
    );

    if (!launcher)
        return false;
    setWindowIcons(launcher);

    addControl(
        launcher, "STATIC",
        "Choose a preset. Start with Low on older hardware.",
        0, 20, 20, 520, 25, 0
    );

    for (int i = 0; i < settings::PRESET_COUNT; ++i) {
        addControl(
            launcher, "BUTTON", settings::presetName(i),
            BS_PUSHBUTTON | WS_TABSTOP,
            20 + i * 104, 55, 98, 35, BUTTON_PRESET + i
        );
    }

    HWND custom = addControl(
        launcher, "BUTTON",
        settingsSaved ? "Custom settings" : "No settings file found",
        BS_PUSHBUTTON | WS_TABSTOP, 20, 100, 202, 35, BUTTON_CUSTOM
    );
    EnableWindow(custom, settingsSaved);

    if (HICON logo = loadLogo(64)) {
        HWND picture = addControl(
            launcher, "STATIC", "", SS_ICON,
            470, 105, 64, 64, 0
        );
        SendMessageA(picture, STM_SETIMAGE, IMAGE_ICON, (LPARAM)logo);
    }

    addControl(
        launcher, "BUTTON", "Full screen",
        BS_AUTOCHECKBOX | WS_TABSTOP, 20, 150, 120, 25, BOX_FULL_SCREEN
    );
    CheckDlgButton(
        launcher, BOX_FULL_SCREEN,
        settings::values[settings::FULL_SCREEN] ? BST_CHECKED : BST_UNCHECKED
    );

    HWND list = addControl(
        launcher, "COMBOBOX", "",
        CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
        150, 150, 200, 220, LIST_RESOLUTION
    );
    const std::vector<settings::DisplayMode>& modes =
        settings::displayModes();
    for (size_t i = 0; i < modes.size(); ++i) {
        char line[80];
        std::sprintf(
            line, "%d x %d, %d-bit",
            modes[i].width, modes[i].height, modes[i].bits
        );
        SendMessageA(list, CB_ADDSTRING, 0, (LPARAM)line);
    }
    SendMessageA(
        list, CB_SETCURSEL, settings::values[settings::RESOLUTION], 0
    );

    ShowWindow(launcher, SW_SHOW);
    if (settingsSaved)
        SetFocus(custom);

    MSG message;

    while (launcherResult == -1
           && GetMessage(&message, 0, 0, 0) > 0) {
        if (!IsDialogMessageA(launcher, &message)) {
            TranslateMessage(&message);
            DispatchMessage(&message);
        }
    }

    return launcherResult == 1;
}

// ---------------------------------------------------------------------------
// OpenGL initialization
// ---------------------------------------------------------------------------

bool initializeOpenGL(HINSTANCE instance) {
    WNDCLASSA wc;
    ZeroMemory(&wc, sizeof(wc));

    wc.style = CS_OWNDC;
    wc.lpfnWndProc = windowProc;
    wc.hInstance = instance;
    wc.lpszClassName = "LegacyTerrainViewer";
    wc.hCursor = LoadCursor(0, IDC_ARROW);

    if (!RegisterClassA(&wc))
        return false;

    // Change the screen mode first, because the drawing format of the window
    // depends on its colour depth.
    screenMode = settings::values[settings::RESOLUTION];
    fullScreen = settings::values[settings::FULL_SCREEN]
        && useScreenMode(true);

    if (fullScreen) {
        const settings::DisplayMode& mode =
            settings::displayModes()[screenMode];
        viewportWidth = mode.width;
        viewportHeight = mode.height;
    }

    windowHandle = CreateWindowA(
        wc.lpszClassName,
        windowTitle.c_str(),
        fullScreen ? WS_POPUP : WS_OVERLAPPEDWINDOW,
        fullScreen ? 0 : CW_USEDEFAULT,
        fullScreen ? 0 : CW_USEDEFAULT,
        viewportWidth, viewportHeight,
        0, 0, instance, 0
    );

    if (!windowHandle)
        return false;
    setWindowIcons(windowHandle);

    deviceContext = GetDC(windowHandle);

    PIXELFORMATDESCRIPTOR format;
    ZeroMemory(&format, sizeof(format));

    format.nSize = sizeof(format);
    format.nVersion = 1;
    format.dwFlags =
        PFD_DRAW_TO_WINDOW
        | PFD_SUPPORT_OPENGL
        | PFD_DOUBLEBUFFER;
    format.iPixelType = PFD_TYPE_RGBA;
    format.cColorBits = 24;
    if (fullScreen && settings::displayModes()[screenMode].bits == 16)
        format.cColorBits = 16;
    format.cDepthBits = 24;
    format.iLayerType = PFD_MAIN_PLANE;

    int selected =
        ChoosePixelFormat(deviceContext, &format);

    if (!selected
        || !SetPixelFormat(
            deviceContext, selected, &format
        )) {
        return false;
    }

    renderingContext =
        wglCreateContext(deviceContext);

    if (!renderingContext
        || !wglMakeCurrent(
            deviceContext, renderingContext
        )) {
        return false;
    }

    glEnable(GL_DEPTH_TEST);
    glEnable(GL_CULL_FACE);
    glEnable(GL_NORMALIZE);
    glShadeModel(GL_SMOOTH);

    fontBase = glGenLists(256);

    HFONT font = CreateFontA(
        -15, 0, 0, 0,
        FW_NORMAL,
        FALSE, FALSE, FALSE,
        ANSI_CHARSET,
        OUT_DEFAULT_PRECIS,
        CLIP_DEFAULT_PRECIS,
        DEFAULT_QUALITY,
        FIXED_PITCH,
        "Courier New"
    );

    HGDIOBJ oldFont =
        SelectObject(deviceContext, font);

    TEXTMETRICA metrics;
    if (GetTextMetricsA(deviceContext, &metrics))
        fontWidth = metrics.tmAveCharWidth;

    BOOL fontOK = wglUseFontBitmapsA(
        deviceContext, 0, 256, fontBase
    );

    SelectObject(deviceContext, oldFont);
    DeleteObject(font);

    if (!fontOK)
        return false;

    ShowWindow(windowHandle, SW_SHOW);
    return true;
}

// ---------------------------------------------------------------------------
// Data folders
// ---------------------------------------------------------------------------

// First folder inside parent that contains the given file, or empty.
std::string folderWithFile(
    const std::string& parent,
    const std::string& filename
) {
    std::vector<std::string> names;
    WIN32_FIND_DATAA found;
    HANDLE search = FindFirstFileA((parent + "\\*").c_str(), &found);

    if (search == INVALID_HANDLE_VALUE)
        return "";

    do {
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
            names.push_back(found.cFileName);
    } while (FindNextFileA(search, &found));
    FindClose(search);

    std::sort(names.begin(), names.end());
    for (size_t i = 0; i < names.size(); ++i) {
        std::string folder = parent + "\\" + names[i];
        if (names[i] != ".." && common::fileExists(
                folder + "\\" + filename
            )) {
            return folder;
        }
    }

    return "";
}

// Find a generated data folder. It may be next to the terrain folder, in the
// current folder, next to the program, or in one of the three folders above
// the program, because Code::Blocks builds to bin\Release. A folder with
// the usual name comes first, then any folder with the right index file.
std::string findDataFolder(
    const std::string& name,
    const std::string& indexFile
) {
    // Data from the converter is all in one folder.
    if (!terrainFolder.empty()
        && common::fileExists(terrainFolder + "\\" + indexFile)) {
        return terrainFolder;
    }

    std::vector<std::string> places;
    if (!terrainFolder.empty())
        places.push_back(terrainFolder + "\\..");
    places.push_back(".");

    std::string program = common::programFolder();
    for (int i = 0; i < 4; ++i) {
        places.push_back(program);
        program += "\\..";
    }

    for (size_t i = 0; i < places.size(); ++i) {
        std::string folder = places[i] + "\\" + name;
        if (common::fileExists(folder + "\\" + indexFile))
            return folder;
    }

    for (size_t i = 0; i < places.size(); ++i) {
        std::string folder = folderWithFile(places[i], indexFile);
        if (!folder.empty())
            return folder;
    }

    return name;
}

// Keep to the frame rate limit. frameStart is when the frame began.
void waitForNextFrame(
    const LARGE_INTEGER& frameStart,
    const LARGE_INTEGER& frequency
) {
    const int limit = settings::values[settings::FRAME_LIMIT] * 30;
    if (limit == 0) {
        Sleep(1);
        return;
    }

    for (;;) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        double left = 1.0 / limit
            - (double)(now.QuadPart - frameStart.QuadPart)
                / frequency.QuadPart;

        if (left <= 0)
            return;
        Sleep(left > 0.002 ? 1 : 0);
    }
}

// ---------------------------------------------------------------------------
// Application entry point
// ---------------------------------------------------------------------------

int WINAPI WinMain(
    HINSTANCE instance,
    HINSTANCE,
    LPSTR commandLine,
    int
) {
    // Existing terrain-folder command-line behavior is unchanged.
    terrainFolder = commandLine;

    while (!terrainFolder.empty()
           && terrainFolder[0] == ' ') {
        terrainFolder.erase(0, 1);
    }

    while (!terrainFolder.empty()
           && terrainFolder[
               terrainFolder.size() - 1
           ] == ' ') {
        terrainFolder.erase(
            terrainFolder.size() - 1
        );
    }

    // A folder dropped on the program comes in quotation marks.
    if (terrainFolder.size() >= 2
        && terrainFolder[0] == '"'
        && terrainFolder[
            terrainFolder.size() - 1
        ] == '"') {
        terrainFolder = terrainFolder.substr(
            1, terrainFolder.size() - 2
        );
    }

    if (terrainFolder.empty()) {
        terrainFolder =
            findDataFolder(tilesLocation, "terrain_index.txt");
    }

    if (!loadIndex(terrainFolder)) {
        MessageBoxA(
            0,
            "Cannot read terrain_index.txt.\n\n"
            "Put the data folders next to the viewer, or launch it with the "
            "prepared terrain folder as an argument.",
            "Historyviewer",
            MB_OK | MB_ICONERROR
        );
        return 1;
    }

    loadProgramInfo();
    if (!chooseSettings(instance))
        return 0;
    settings::rememberStart();

    if (!initializeOpenGL(instance)) {
        MessageBoxA(
            0,
            "OpenGL initialization failed.",
            "Historyviewer",
            MB_OK | MB_ICONERROR
        );
        return 1;
    }

    common::initializeGraphics();
    common::setTextureOptions(
        settings::values[settings::TEXTURE_SIZE],
        settings::values[settings::TEXTURE_COMPRESSION] != 0
    );

    const std::string landcoverFolder =
        findDataFolder(landcoverLocation, "vegetation_index.txt");

    // Textures must be created while the OpenGL context is current.
    std::string vegetationError;

    if (!vegetation::initialize(
        landcoverFolder,
        vegetationError
    )) {
        MessageBoxA(
            windowHandle,
            vegetationError.c_str(),
            "Vegetation initialization failed",
            MB_OK | MB_ICONWARNING
        );

        vegetation::enabled = false;
    }

    unsigned int matchedVegetationTiles = 0;
    for (size_t i = 0; i < tiles.size(); ++i) {
        tiles[i].vegetationFilename =
            vegetation::filenameForTerrain(
                tiles[i].filename
            );
        if (!tiles[i].vegetationFilename.empty())
            ++matchedVegetationTiles;
    }

    if (vegetation::enabled
        && !tiles.empty()
        && matchedVegetationTiles == 0) {
        MessageBoxA(
            windowHandle,
            "Vegetation assets loaded, but no vegetation tiles matched "
            "the terrain index.\nCheck terrain tile names and the packed "
            "vegetation_index.txt.",
            "Vegetation tile mapping",
            MB_OK | MB_ICONWARNING
        );
    }

    // Initialize shared building materials and optional tile mappings.

    std::string buildingError;

    if (!buildings.initialize(
        findDataFolder(buildingsLocation, "building_index.txt"),
        buildingError
    )) {
        MessageBoxA(
            windowHandle,
            buildingError.c_str(),
            "Building initialization failed",
            MB_OK | MB_ICONWARNING
        );

        // Terrain and vegetation still work if buildings cannot load.
        buildings.enabled = false;
    }


    std::string roadError;

    if (!roads.initialize(
        findDataFolder(roadsLocation, "road_index.txt"),
        roadError
    )) {
        MessageBoxA(
            windowHandle,
            roadError.c_str(),
            "Road initialization failed",
            MB_OK | MB_ICONWARNING
        );

        roads.enabled = false;
    }

    unsigned int matchedRoadTiles = 0;

    for (size_t i = 0; i < tiles.size(); ++i) {
        tiles[i].roadFilename =
            roads.filenameForTerrain(tiles[i].filename);

        if (!tiles[i].roadFilename.empty())
            ++matchedRoadTiles;
    }

    if (roads.indexedTileCount() > 0 && matchedRoadTiles == 0) {
        MessageBoxA(
            windowHandle,
            "Road files were indexed, but none matched terrain filenames.",
            "Road tile mapping",
            MB_OK | MB_ICONWARNING
        );
    }

    if (initializeGroundMaterials(landcoverFolder)
        && initializeGroundIndex(landcoverFolder)) {
        groundEnabled = true;
    } else {
        shutdownGround();
        MessageBoxA(
            windowHandle,
            "Ground material package was not found or is invalid.\n"
            "Terrain will render with the legacy untextured mode.",
            "Ground materials",
            MB_OK | MB_ICONWARNING
        );
    }

    for (size_t i = 0; i < tiles.size(); ++i) {
        std::map<std::string, std::string>::const_iterator found =
            groundFiles.find(common::fileKey(tiles[i].filename));
        if (found != groundFiles.end())
            tiles[i].groundFilename = found->second;
    }



    unsigned int matchedBuildingTiles = 0;

    for (size_t i = 0; i < tiles.size(); ++i) {
        tiles[i].buildingFilename =
            buildings.filenameForTerrain(
                tiles[i].filename
            );

        if (!tiles[i].buildingFilename.empty())
            ++matchedBuildingTiles;
    }

    if (buildings.indexedTileCount() > 0
        && matchedBuildingTiles == 0) {
        MessageBoxA(
            windowHandle,
            "Building files were indexed, but none matched "
            "terrain filenames.\n"
            "Check that the buildings were generated "
            "for this terrain dataset.",
            "Building tile mapping",
            MB_OK | MB_ICONWARNING
        );
    }

    // The car is optional, and it is made by convert_wallroofer_tiles.py.
    car::initialize(
        findDataFolder("tapiola2000", "car\\vasa.car") + "\\car\\vasa.car"
    );

    car::loadSettings(common::programFolder() + "\\car.ini");

    // Start the worker only after the indexes and textures are ready.
    InitializeCriticalSection(&loaderLock);

    loaderEvent = CreateEventA(
        0, FALSE, FALSE, 0
    );

    if (loaderEvent) {
        loaderThread = CreateThread(
            0, 0, loaderMain, 0, 0, 0
        );
    }

    if (!loaderEvent || !loaderThread) {
        MessageBoxA(
            0,
            "Cannot start the background loader.",
            "Historyviewer",
            MB_OK | MB_ICONERROR
        );

        if (loaderEvent)
            CloseHandle(loaderEvent);

        DeleteCriticalSection(&loaderLock);

        car::shutdown();
        buildings.shutdown();
        roads.shutdown();
        vegetation::shutdown();
        shutdownGround();

        if (fontBase)
            glDeleteLists(fontBase, 256);

        wglMakeCurrent(0, 0);
        wglDeleteContext(renderingContext);
        ReleaseDC(windowHandle, deviceContext);
        DestroyWindow(windowHandle);

        return 1;
    }

    applyViewerSettings();
    placeStartCamera();

    LARGE_INTEGER frequency;
    LARGE_INTEGER previous;
    LARGE_INTEGER now;

    // Let Sleep() wait for one millisecond instead of ten or more.
    timeBeginPeriod(1);
    QueryPerformanceFrequency(&frequency);
    QueryPerformanceCounter(&previous);

    double fpsTime = 0;
    int fpsFrames = 0;

    while (running) {
        MSG message;

        while (PeekMessage(
            &message, 0, 0, 0, PM_REMOVE
        )) {
            if (message.message == WM_QUIT)
                running = false;

            TranslateMessage(&message);
            DispatchMessage(&message);
        }

        if (!running)
            break;

        QueryPerformanceCounter(&now);

        double dt =
            (double)(
                now.QuadPart - previous.QuadPart
            ) / frequency.QuadPart;

        previous = now;
        dt = std::min(dt, 0.1);

        updateMouseCapture();
        updateCamera(dt);
        updateDriveTiles();
        updateStreaming();
        render();

        fpsTime += dt;
        ++fpsFrames;

        if (fpsTime >= 0.5) {
            fps = fpsFrames / fpsTime;
            fpsTime = 0;
            fpsFrames = 0;
        }

        waitForNextFrame(now, frequency);
    }
    timeEndPeriod(1);
    releaseMouse();

    if (fullScreen) {
        fullScreen = false;
        useScreenMode(false);
    }

    // Cooperatively stop the background loader.
    InterlockedExchange(&loaderStop, 1);

    EnterCriticalSection(&loaderLock);
    requests.clear();
    LeaveCriticalSection(&loaderLock);

    SetEvent(loaderEvent);

    // Keep servicing Windows messages until the loader has really stopped.
    for (;;) {
        DWORD waitResult = MsgWaitForMultipleObjects(
            1,
            &loaderThread,
            FALSE,
            INFINITE,
            QS_ALLINPUT
        );

        if (waitResult == WAIT_OBJECT_0) {
            break;
        }

        if (waitResult == WAIT_OBJECT_0 + 1) {
            MSG message;

            while (PeekMessage(
                &message, 0, 0, 0, PM_REMOVE
            )) {
                if (message.message != WM_QUIT) {
                    TranslateMessage(&message);
                    DispatchMessage(&message);
                }
            }
        } else {
            // Do not free objects that a live worker may still access.
            ExitProcess(1);
        }
    }

    CloseHandle(loaderThread);
    CloseHandle(loaderEvent);

    // Release any results that the main thread had not yet adopted.
    for (size_t i = 0; i < results.size(); ++i) {
        delete results[i].mesh;
        delete results[i].plants;
        delete results[i].structures;
        delete results[i].roadsData;
        delete results[i].groundData;
        delete results[i].driveGround;
    }

    std::map<int, DriveTile>::iterator item;
    for (item = driveTiles.begin(); item != driveTiles.end(); ++item)
        delete item->second.ground;

    // Release all resident tile data.
    for (size_t i = 0; i < tiles.size(); ++i) {
        delete tiles[i].mesh;
        delete tiles[i].plants;
        delete tiles[i].structures;
        delete tiles[i].roadsData;
        delete tiles[i].groundData;

    }

    DeleteCriticalSection(&loaderLock);

    // Release OpenGL resources while the context still exists.
    if (fontBase)
        glDeleteLists(fontBase, 256);

    car::shutdown();
    vegetation::shutdown();
    buildings.shutdown();
    roads.shutdown();
    shutdownGround();

    wglMakeCurrent(0, 0);
    wglDeleteContext(renderingContext);

    ReleaseDC(windowHandle, deviceContext);
    DestroyWindow(windowHandle);

    return 0;
}

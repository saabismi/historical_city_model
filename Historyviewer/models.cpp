#include "models.h"

#include <algorithm>
#include <cstring>

using namespace common;

namespace models {

const Format BUILDINGS = {
    "building", "BUILDING", "BLD2", 0, 100000, 4000000, false
};

// A road also stores its road class and surface material. The generator
// writes the texture axes the other way round.
const Format ROADS = {
    "road", "ROAD", "ROAD1", 8, 500000, 8000000, true
};

static const unsigned int NO_MATERIAL = 0xFFFFFFFFu;

// Category of small parts, such as drainpipes and window frames.
static const unsigned int DETAIL_CATEGORY = 100;
static const unsigned int UNKNOWN_MATERIAL = 0xFFFFFFFEu;

// ---------------------------------------------------------------------------
// Tile data
// ---------------------------------------------------------------------------

void Data::upload() {
    if (vertices.empty())
        return;

    if (buffer.upload(&vertices[0], vertices.size() * sizeof(Vertex)))
        std::vector<Vertex>().swap(vertices);
}

std::size_t Data::bytes() const {
    return sizeof(Data)
        + items.capacity() * sizeof(Item)
        + groups.capacity() * sizeof(Group)
        + vertices.capacity() * sizeof(Vertex)
        + buffer.bytes();
}

// ---------------------------------------------------------------------------
// Initialization
// ---------------------------------------------------------------------------

Layer::Layer(const Format& layerFormat)
    : enabled(true),
      drawnItems(0),
      drawnTriangles(0),
      format(layerFormat),
      maximumDistance(1200),
      detailDistance(400),
      currentMaterial(UNKNOWN_MATERIAL),
      brightness(1),
      failedLoads(0) {}

bool Layer::initialize(const std::string& folder, std::string& error) {
    shutdown();
    InterlockedExchange(&failedLoads, 0);

    const std::string name = format.name;
    const std::string materialsName = name + "_materials.txt";
    const std::string indexName = name + "_index.txt";

    if (sizeof(Vertex) != 32) {
        error = "Unsupported compiler data layout.";
        return false;
    }

    std::ifstream materials((folder + "\\" + materialsName).c_str());
    std::string line;
    unsigned int count = 0;

    if (!readLine(materials, line)
        || line != std::string(format.title) + "_MATERIALS_V1"
        || !readNumber(materials, count)
        || count == 0 || count > 4096) {
        error = "Cannot read valid " + materialsName + ".";
        return false;
    }

    textures.assign(count, 0);
    transparentTextures.assign(count, false);
    drivableMaterials.assign(count, true);

    for (unsigned int i = 0; i < count; ++i) {
        unsigned int identifier;
        std::string materialName;
        std::string relative;

        if (!readNumber(materials, identifier)
            || identifier != i
            || !readLine(materials, materialName)
            || !readLine(materials, relative)) {
            error = "Invalid " + name + " material record.";
            shutdown();
            return false;
        }

        const char* const notGround[] = {
            "water", "wire", "pole", "insulator", "pipe", "reflector"
        };
        for (int j = 0; j < 6; ++j) {
            if (materialName.find(notGround[j]) != std::string::npos)
                drivableMaterials[i] = false;
        }

        std::string filename = joinPath(folder, relative);
        bool transparent = false;
        textures[i] = loadTexture(filename, TEXTURE_REPEATING, &transparent);
        transparentTextures[i] = transparent;

        if (!textures[i]) {
            error = "Cannot load " + name + " texture:\n" + filename;
            shutdown();
            return false;
        }
    }

    glBindTexture(GL_TEXTURE_2D, 0);

    std::ifstream index((folder + "\\" + indexName).c_str());

    if (!readLine(index, line)
        || line != std::string(format.title) + "_INDEX_V1"
        || !readNumber(index, count)
        || count > 100000) {
        error = "Cannot read valid " + indexName + ".";
        shutdown();
        return false;
    }

    // Terrain tiles that are not listed simply have no models.
    for (unsigned int i = 0; i < count; ++i) {
        std::string terrainName;
        std::string relative;

        if (!readLine(index, terrainName) || !readLine(index, relative)) {
            error = "Truncated " + indexName + ".";
            shutdown();
            return false;
        }

        std::string filename = joinPath(folder, relative);

        if (!fileExists(filename)) {
            OutputDebugStringA(
                ("Missing, skipping: " + filename + "\n").c_str()
            );
            continue;
        }

        std::string key = fileKey(terrainName);

        if (tileFiles.find(key) != tileFiles.end()) {
            error = "Duplicate terrain entry in " + indexName + ":\n"
                + terrainName;
            shutdown();
            return false;
        }

        tileFiles[key] = filename;
    }

    return true;
}

std::string Layer::filenameForTerrain(
    const std::string& terrainFilename
) const {
    std::map<std::string, std::string>::const_iterator found =
        tileFiles.find(fileKey(terrainFilename));

    return found == tileFiles.end() ? "" : found->second;
}

void Layer::shutdown() {
    for (std::size_t i = 0; i < textures.size(); ++i)
        deleteTexture(textures[i]);

    textures.clear();
    transparentTextures.clear();
    drivableMaterials.clear();
    tileFiles.clear();
}

// ---------------------------------------------------------------------------
// Background loading
// ---------------------------------------------------------------------------

bool Layer::readData(
    std::ifstream& file,
    Data& data,
    bool details,
    bool (*cancelled)()
) {
    file.seekg(0, std::ios::end);
    const std::size_t fileBytes = (std::size_t)file.tellg();
    file.seekg(0, std::ios::beg);

    char signature[8];
    const std::size_t signatureLength = std::strlen(format.signature);
    unsigned int itemCount;

    if (!readBytes(file, signature, signatureLength)
        || std::memcmp(signature, format.signature, signatureLength) != 0
        || !readBytes(file, &itemCount, 4)
        || itemCount > format.maximumItems) {
        return false;
    }

    // Nearly all of the file is vertices. Reserving once avoids copies.
    if (details) {
        data.vertices.reserve(
            std::min(fileBytes / sizeof(Vertex), format.maximumVertices)
        );
    }

    for (unsigned int i = 0; i < itemCount; ++i) {
        if (cancelled())
            return false;

        Item item;
        unsigned short idLength;
        char extra[8];

        // The item's own ID is not needed for drawing.
        if (!readBytes(file, &idLength, 2) || idLength == 0)
            return false;
        file.seekg(idLength, std::ios::cur);

        if (!readBytes(file, &item.easting, 8)
            || !readBytes(file, &item.northing, 8)
            || !readBytes(file, &item.elevation, 8)
            || !readBytes(file, item.minimum, 12)
            || !readBytes(file, item.maximum, 12)
            || !readBytes(file, extra, format.extraBytes)
            || !readBytes(file, &item.groupCount, 4)
            || item.groupCount > 4096) {
            return false;
        }

        if (!finiteValue(item.easting)
            || !finiteValue(item.northing)
            || !finiteValue(item.elevation)) {
            return false;
        }

        for (int axis = 0; axis < 3; ++axis) {
            if (!finiteValue(item.minimum[axis])
                || !finiteValue(item.maximum[axis])
                || item.minimum[axis] > item.maximum[axis]) {
                return false;
            }
        }

        item.firstGroup = (unsigned int)data.groups.size();
        item.detail = item.groupCount > 0;

        for (unsigned int j = 0; j < item.groupCount; ++j) {
            Group group;
            unsigned int category; // Wall, roof, floor or small part.

            if (!readBytes(file, &category, 4)
                || !readBytes(file, &group.material, 4)
                || !readBytes(file, &group.count, 4)
                || group.count % 3 != 0) {
                return false;
            }

            if (group.material != NO_MATERIAL
                && group.material >= textures.size()) {
                return false;
            }

            if (category != DETAIL_CATEGORY)
                item.detail = false;

            if (category == DETAIL_CATEGORY && !details) {
                const std::streamoff bytes =
                    (std::streamoff)group.count * sizeof(Vertex);
                if (bytes > (std::streamoff)fileBytes)
                    return false;
                file.seekg(bytes, std::ios::cur);
                continue;
            }

            // Limit the vertices of one file to protect a 32-bit process.
            if (group.count
                > format.maximumVertices - data.vertices.size()) {
                return false;
            }

            // Read in blocks, so that a damaged count cannot reserve
            // memory for vertices that are not in the file.
            group.first = (unsigned int)data.vertices.size();

            for (unsigned int done = 0; done < group.count; ) {
                if (cancelled())
                    return false;

                Vertex block[512];
                unsigned int count = std::min(512u, group.count - done);

                if (!readBytes(file, block, count * sizeof(Vertex)))
                    return false;

                for (unsigned int k = 0; k < count; ++k) {
                    const float* values = &block[k].x;
                    for (int value = 0; value < 8; ++value) {
                        if (!finiteValue(values[value]))
                            return false;
                    }

                    if (format.swapTextureAxes)
                        std::swap(block[k].u, block[k].v);
                }

                data.vertices.insert(
                    data.vertices.end(), block, block + count
                );
                done += count;
            }

            data.groups.push_back(group);
        }

        item.groupCount =
            (unsigned int)data.groups.size() - item.firstGroup;
        if (item.groupCount > 0)
            data.items.push_back(item);
    }

    return !cancelled();
}

Data* Layer::load(
    const std::string& filename,
    bool details,
    bool (*cancelled)()
) {
    if (filename.empty() || cancelled())
        return 0;

    Data* data = new Data;

    try {
        std::ifstream file(filename.c_str(), std::ios::binary);

        if (file && readData(file, *data, details, cancelled))
            return data;

    } catch (...) {
        // Running out of memory is reported as a failed load below.
    }

    delete data;

    if (!cancelled()) {
        InterlockedIncrement(&failedLoads);
        OutputDebugStringA(("Cannot load " + filename + "\n").c_str());
    }

    return 0;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void Layer::setMaximumDistance(double distance) {
    maximumDistance = std::max(1.0, distance);
}

void Layer::setDetailDistance(double distance) {
    detailDistance = std::max(0.0, distance);
}

void Layer::begin(bool wireframe, bool lighting) {
    drawnItems = 0;
    drawnTriangles = 0;
    currentMaterial = UNKNOWN_MATERIAL;

    glPushAttrib(
        GL_ENABLE_BIT | GL_TEXTURE_BIT | GL_COLOR_BUFFER_BIT
        | GL_DEPTH_BUFFER_BIT | GL_POLYGON_BIT | GL_CURRENT_BIT
        | GL_LIGHTING_BIT
    );
    glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);

    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glAlphaFunc(GL_GREATER, 0.5f);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);

    // Without lighting the colours are a little darker, as in the shade.
    brightness = lighting ? 1.0f : 0.8f;
    if (lighting)
        glEnable(GL_LIGHTING);
    else
        glDisable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_NORMALIZE);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);

    // Both sides are drawn, so that thin roof overhangs show from below.
    glDisable(GL_CULL_FACE);
    glPolygonMode(GL_FRONT_AND_BACK, wireframe ? GL_LINE : GL_FILL);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

    glDisableClientState(GL_COLOR_ARRAY);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
}

void Layer::end() {
    glPopClientAttrib();
    glPopAttrib();
}

// Change the texture only when it differs from the previous group's.
void Layer::useMaterial(unsigned int material) {
    if (material == currentMaterial)
        return;

    // Alpha testing slows down old graphics cards, so it is used only for
    // the textures that need it.
    if (material != NO_MATERIAL && transparentTextures[material])
        glEnable(GL_ALPHA_TEST);
    else
        glDisable(GL_ALPHA_TEST);

    if (material == NO_MATERIAL) {
        glDisable(GL_TEXTURE_2D);
        glColor3f(
            0.45f * brightness, 0.43f * brightness, 0.40f * brightness
        );
    } else {
        glEnable(GL_TEXTURE_2D);
        glBindTexture(GL_TEXTURE_2D, textures[material]);
        glColor3f(brightness, brightness, brightness);
    }

    currentMaterial = material;
}

void Layer::render(const Data* data, const View& view) {
    if (!enabled || !data
        || (data->vertices.empty() && data->buffer.empty())) {
        return;
    }

    const double rangeSquared = maximumDistance * maximumDistance;
    const double detailRange = std::min(maximumDistance, detailDistance);
    bool arraysReady = false;

    for (std::size_t i = 0; i < data->items.size(); ++i) {
        const Item& item = data->items[i];

        const double position[3] = {
            item.easting - view.easting,
            item.elevation - view.elevation,
            view.northing - item.northing
        };

        double minimum[3], maximum[3];
        for (int axis = 0; axis < 3; ++axis) {
            minimum[axis] = position[axis] + item.minimum[axis];
            maximum[axis] = position[axis] + item.maximum[axis];
        }

        if (!visibleBox(minimum, maximum, view.planes)
            || boxDistanceSquared(minimum, maximum)
                > (item.detail ? detailRange * detailRange : rangeSquared)
            || (item.detail && detailRange <= 0)) {
            continue;
        }

        // All items of a tile share one vertex array.
        if (!arraysReady) {
            data->buffer.bind();
            const char* start = data->buffer.empty()
                ? (const char*)&data->vertices[0]
                : 0;

            glVertexPointer(3, GL_FLOAT, sizeof(Vertex), start);
            glNormalPointer(GL_FLOAT, sizeof(Vertex), start + 12);
            glTexCoordPointer(2, GL_FLOAT, sizeof(Vertex), start + 24);
            arraysReady = true;
        }

        // Road markings and window frames are just above other surfaces.
        // Moved a little closer in depth, they win over them.
        if (item.detail) {
            glEnable(GL_POLYGON_OFFSET_FILL);
            glPolygonOffset(-1, -2);
        } else {
            glDisable(GL_POLYGON_OFFSET_FILL);
        }

        glPushMatrix();
        glTranslated(position[0], position[1], position[2]);

        for (unsigned int j = 0; j < item.groupCount; ++j) {
            const Group& group = data->groups[item.firstGroup + j];
            if (group.count == 0)
                continue;

            useMaterial(group.material);
            glDrawArrays(GL_TRIANGLES, group.first, group.count);
            drawnTriangles += group.count / 3;
        }

        glPopMatrix();
        ++drawnItems;
    }

    if (arraysReady)
        data->buffer.unbind();
}

// ---------------------------------------------------------------------------
// Diagnostics
// ---------------------------------------------------------------------------

bool Layer::drivable(unsigned int material) const {
    return material >= drivableMaterials.size()
        || drivableMaterials[material];
}

unsigned int Layer::indexedTileCount() const {
    return (unsigned int)tileFiles.size();
}

long Layer::failedLoadCount() {
    return (long)InterlockedCompareExchange(&failedLoads, 0, 0);
}

} // namespace models

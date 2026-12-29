#include "car.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

namespace car {

using common::readBytes;

namespace {

const double PI = 3.14159265358979323846;
const double CELL = 3; // Metres.

// Driving, the same values as in the Godot viewer.
const double TOP_SPEED = 120 / 3.6;     // Metres per second.
const double TOP_REVERSE = 20 / 3.6;
const double ACCELERATION = 3;          // Fades towards the top speed.
const double BRAKING = 8;
const double COASTING = 0.8;            // Slowing down without the pedals.
const double STEERING_LIMIT = 35 * PI / 180;
const double STEERING_SPEED = 70 * PI / 180;

// Steering gets smaller with speed, so that the sideways acceleration stays
// below this.
const double MAXIMUM_CORNERING = 15;

const double CAMERA_NEAREST = 3;
const double CAMERA_FARTHEST = 60;

struct Vertex {
    float x, y, z;
    float nx, ny, nz;
    unsigned char colour[4];
};

struct Part {
    float at[3];
    float radius;
    std::vector<Vertex> vertices; // Empty once in graphics memory.
    std::vector<unsigned short> indices;
    unsigned int vertexCount;
    unsigned int indexCount;
    common::Buffer vertexBuffer;
    common::Buffer indexBuffer;

    Part()
        : radius(0),
          vertexCount(0),
          indexCount(0),
          vertexBuffer(common::VERTEX_BUFFER),
          indexBuffer(common::INDEX_BUFFER) {}
};

// The body, then the wheels: front left, front right, rear left, rear right.
const int PART_COUNT = 5;
Part* parts = 0;

double wheelbase = 2.4;
double track = 1.4;

double heading = 0;
double speed = 0;    // Metres per second, negative when reversing.
double steering = 0; // Positive to the left.
double wheelTurn[4] = { 0, 0, 0, 0 };
double heights[4] = { 0, 0, 0, 0 }; // Ground under each wheel.
bool grounded = false; // False until the ground under the car is loaded.

double cameraYaw = 0;
double cameraPitch = 0;
double cameraDistance = 7;

double limited(double value, double low, double high) {
    return std::max(low, std::min(high, value));
}

double moveTowards(double value, double wanted, double step) {
    return value + limited(wanted - value, -step, step);
}

double wrapped(double angle) {
    return angle - 2 * PI * std::floor(angle / (2 * PI) + 0.5);
}

void unit(double vector[3]) {
    const double length = std::sqrt(
        vector[0]*vector[0] + vector[1]*vector[1] + vector[2]*vector[2]
    );
    for (int i = 0; i < 3; ++i)
        vector[i] /= length;
}

void cross(const double a[3], const double b[3], double result[3]) {
    result[0] = a[1]*b[2] - a[2]*b[1];
    result[1] = a[2]*b[0] - a[0]*b[2];
    result[2] = a[0]*b[1] - a[1]*b[0];
}

bool readPart(std::ifstream& file, Part& part) {
    if (!readBytes(file, part.at, sizeof(part.at))
        || !readBytes(file, &part.radius, 4)
        || !readBytes(file, &part.vertexCount, 4)
        || !readBytes(file, &part.indexCount, 4)
        || part.vertexCount == 0 || part.vertexCount > 65536
        || part.indexCount == 0 || part.indexCount > 3000000
        || part.indexCount % 3 != 0) {
        return false;
    }

    part.vertices.resize(part.vertexCount);
    part.indices.resize(part.indexCount);

    if (!readBytes(
            file, &part.vertices[0], part.vertexCount * sizeof(Vertex)
        )
        || !readBytes(file, &part.indices[0], part.indexCount * 2)) {
        return false;
    }

    for (unsigned int i = 0; i < part.indexCount; ++i) {
        if (part.indices[i] >= part.vertexCount)
            return false;
    }
    return true;
}

void drawPart(const Part& part) {
    part.vertexBuffer.bind();
    part.indexBuffer.bind();

    const char* start = part.vertexBuffer.empty()
        ? (const char*)&part.vertices[0]
        : 0;
    glVertexPointer(3, GL_FLOAT, sizeof(Vertex), start);
    glNormalPointer(GL_FLOAT, sizeof(Vertex), start + 12);
    glColorPointer(4, GL_UNSIGNED_BYTE, sizeof(Vertex), start + 24);

    glDrawElements(
        GL_TRIANGLES, (GLsizei)part.indexCount, GL_UNSIGNED_SHORT,
        part.indexBuffer.empty() ? (const void*)&part.indices[0] : 0
    );

    part.vertexBuffer.unbind();
    part.indexBuffer.unbind();
}

void drive(double seconds, const Controls& controls) {
    if (controls.forward && !controls.back) {
        if (speed < 0) {
            speed = std::min(speed + BRAKING * seconds, 0.0);
        } else {
            const double share = speed / TOP_SPEED;
            speed = std::min(
                speed + ACCELERATION * (1 - share * share) * seconds,
                TOP_SPEED
            );
        }
    } else if (controls.back && !controls.forward) {
        if (speed > 0)
            speed = std::max(speed - BRAKING * seconds, 0.0);
        else
            speed = std::max(
                speed - ACCELERATION * 0.7 * seconds, -TOP_REVERSE
            );
    } else {
        speed = moveTowards(
            speed, 0, (controls.forward ? BRAKING : COASTING) * seconds
        );
    }

    double limit = STEERING_LIMIT;
    if (std::fabs(speed) > 0.1) {
        limit = std::min(limit, std::atan(
            wheelbase * MAXIMUM_CORNERING / (speed * speed)
        ));
    }
    const double wanted =
        (controls.left ? limit : 0) - (controls.right ? limit : 0);
    steering = moveTowards(steering, wanted, STEERING_SPEED * seconds);

    // The rear axle goes where the car points, and the front wheels turn
    // the car around it.
    heading = wrapped(
        heading - speed * std::tan(steering) / wheelbase * seconds
    );
    x += std::sin(heading) * speed * seconds;
    z -= std::cos(heading) * speed * seconds;

    for (int i = 0; i < 4; ++i) {
        wheelTurn[i] = wrapped(
            wheelTurn[i] - speed * seconds / parts[i + 1].radius
        );
    }
}

// Read the ground under the wheels. Returns false if there was none.
bool followGround(double seconds, GroundHeight ground) {
    // Kerbs become short ramps. Faster at speed, so that the car does not
    // sink into slopes.
    const double share = grounded
        ? 1 - std::exp(-(15 + 3 * std::fabs(speed)) * seconds)
        : 1;
    bool found = false;

    for (int i = 0; i < 4; ++i) {
        const double side = i % 2 == 0 ? -track / 2 : track / 2;
        const double ahead = i < 2 ? wheelbase : 0;
        double height;

        if (ground(
            x + std::cos(heading) * side + std::sin(heading) * ahead,
            y,
            z + std::sin(heading) * side - std::cos(heading) * ahead,
            height
        )) {
            heights[i] += (height - heights[i]) * share;
            found = true;
        } else if (!grounded) {
            return false;
        }
    }

    if (found)
        y = (heights[2] + heights[3]) / 2;
    return found;
}

} // namespace

// ---------------------------------------------------------------------------
// Ground
// ---------------------------------------------------------------------------

Ground::Ground(double tileWidth, double tileHeight)
    : columns(std::max(1, (int)std::ceil(tileWidth / CELL))),
      rows(std::max(1, (int)std::ceil(tileHeight / CELL))) {}

int Ground::cell(double position) const {
    return (int)std::floor(position / CELL);
}

void Ground::add(const float a[3], const float b[3], const float c[3]) {
    triangles.insert(triangles.end(), a, a + 3);
    triangles.insert(triangles.end(), b, b + 3);
    triangles.insert(triangles.end(), c, c + 3);
}

void Ground::finish() {
    const unsigned int count = (unsigned int)(triangles.size() / 9);
    cellStarts.assign((std::size_t)columns * rows + 1, 0);

    // First count the triangles of each cell, then list them.
    for (int pass = 0; pass < 2; ++pass) {
        for (unsigned int i = 0; i < count; ++i) {
            const float* t = &triangles[(std::size_t)i * 9];
            const int left = std::max(
                0, cell(std::min(t[0], std::min(t[3], t[6])))
            );
            const int right = std::min(
                columns - 1, cell(std::max(t[0], std::max(t[3], t[6])))
            );
            const int top = std::max(
                0, cell(std::min(t[2], std::min(t[5], t[8])))
            );
            const int bottom = std::min(
                rows - 1, cell(std::max(t[2], std::max(t[5], t[8])))
            );

            for (int row = top; row <= bottom; ++row) {
                for (int column = left; column <= right; ++column) {
                    unsigned int& start =
                        cellStarts[(std::size_t)row * columns + column];
                    if (pass == 0)
                        ++start;
                    else
                        cellTriangles[--start] = i;
                }
            }
        }

        if (pass == 0) {
            // Each start is now the end of its cell. Listing the triangles
            // moves it back to the beginning.
            for (std::size_t i = 1; i < cellStarts.size(); ++i)
                cellStarts[i] += cellStarts[i - 1];
            cellTriangles.resize(cellStarts.back());
        }
    }
}

bool Ground::height(double px, double pz, double top, double& result) const {
    const int column = cell(px);
    const int row = cell(pz);
    if (column < 0 || column >= columns || row < 0 || row >= rows
        || cellStarts.empty()) {
        return false;
    }

    const std::size_t index = (std::size_t)row * columns + column;
    bool foundBelow = false;
    bool found = false;

    for (unsigned int i = cellStarts[index]; i < cellStarts[index + 1]; ++i) {
        const float* t = &triangles[(std::size_t)cellTriangles[i] * 9];
        const double ax = t[3] - t[0], az = t[5] - t[2];
        const double bx = t[6] - t[0], bz = t[8] - t[2];
        const double area = ax * bz - az * bx;
        if (std::fabs(area) < 1e-9)
            continue; // Upright.

        const double u = ((px - t[0]) * bz - (pz - t[2]) * bx) / area;
        const double v = ((pz - t[2]) * ax - (px - t[0]) * az) / area;
        if (u < -1e-4 || v < -1e-4 || u + v > 1.0001)
            continue;

        const double y = t[1] + u * (t[4] - t[1]) + v * (t[7] - t[1]);
        if (y <= top) {
            if (!foundBelow || y > result)
                result = y;
            foundBelow = true;
        } else if (!foundBelow && (!found || y < result)) {
            result = y;
        }
        found = true;
    }

    return found;
}

// ---------------------------------------------------------------------------
// Driving
// ---------------------------------------------------------------------------

bool driving = false;
double x = 0;
double y = 0;
double z = 0;

bool initialize(const std::string& filename) {
    shutdown();

    std::ifstream file(filename.c_str(), std::ios::binary);
    char signature[4];
    float sizes[2];

    if (!file || sizeof(Vertex) != 28
        || !readBytes(file, signature, 4)
        || std::memcmp(signature, "CAR1", 4) != 0
        || !readBytes(file, sizes, sizeof(sizes))
        || !(sizes[0] > 0.1f && sizes[0] < 100)
        || !(sizes[1] > 0.1f && sizes[1] < 100)) {
        return false;
    }

    wheelbase = sizes[0];
    track = sizes[1];
    parts = new Part[PART_COUNT];

    for (int i = 0; i < PART_COUNT; ++i) {
        if (!readPart(file, parts[i])
            || (i > 0 && !(parts[i].radius > 0.01f))) {
            shutdown();
            return false;
        }
    }

    for (int i = 0; i < PART_COUNT; ++i) {
        Part& part = parts[i];
        if (part.vertexBuffer.upload(
                &part.vertices[0], part.vertexCount * sizeof(Vertex)
            )) {
            std::vector<Vertex>().swap(part.vertices);
        }
        if (part.indexBuffer.upload(
                &part.indices[0], part.indexCount * 2
            )) {
            std::vector<unsigned short>().swap(part.indices);
        }
    }
    return true;
}

bool available() {
    return parts != 0;
}

void shutdown() {
    delete[] parts;
    parts = 0;
    driving = false;
}

void enter(double atX, double atY, double atZ, double yaw) {
    if (!parts)
        return;

    heading = wrapped(yaw);
    speed = 0;
    steering = 0;
    cameraYaw = 0;
    cameraPitch = -0.25;
    for (int i = 0; i < 4; ++i)
        wheelTurn[i] = 0;

    // The middle of the car goes to the given place.
    x = atX - std::sin(heading) * wheelbase / 2;
    y = atY;
    z = atZ + std::cos(heading) * wheelbase / 2;
    grounded = false;
    driving = true;
}

void leave() {
    driving = false;
}

void update(double seconds, const Controls& controls, GroundHeight ground) {
    if (grounded) {
        drive(seconds, controls);
        followGround(seconds, ground);
    } else {
        grounded = followGround(0, ground);
        if (!grounded)
            std::fill(heights, heights + 4, y);
    }
}

void turnCamera(double yaw, double pitch) {
    cameraYaw = wrapped(cameraYaw + yaw);
    cameraPitch = limited(cameraPitch + pitch, -1.4, 0.3);
}

void zoomCamera(double steps) {
    cameraDistance = limited(
        cameraDistance * std::pow(1 / 1.12, steps),
        CAMERA_NEAREST, CAMERA_FARTHEST
    );
}

void placeCamera(
    GroundHeight ground,
    double position[3],
    double& yaw,
    double& pitch
) {
    const double target[3] = {
        x + std::sin(heading) * wheelbase / 2,
        y + 1.1,
        z - std::cos(heading) * wheelbase / 2
    };
    const double direction = heading + cameraYaw;

    position[0] = target[0]
        - std::sin(direction) * std::cos(cameraPitch) * cameraDistance;
    position[1] = target[1] - std::sin(cameraPitch) * cameraDistance;
    position[2] = target[2]
        + std::cos(direction) * std::cos(cameraPitch) * cameraDistance;

    double height;
    if (grounded
        && ground(position[0], position[1], position[2], height)) {
        position[1] = std::max(position[1], height + 0.5);
    }

    yaw = direction;
    pitch = std::atan2(
        target[1] - position[1], std::cos(cameraPitch) * cameraDistance
    );
}

double speedKmh() {
    return std::fabs(speed) * 3.6;
}

// ---------------------------------------------------------------------------
// Drawing
// ---------------------------------------------------------------------------

void render(double cameraX, double cameraY, double cameraZ, bool wireframe) {
    if (!driving || !parts)
        return;

    // Tilt the car with the ground under its wheels.
    const double ahead[3] = { std::sin(heading), 0, -std::cos(heading) };
    double back[3] = {
        -ahead[0] * wheelbase,
        (heights[2] + heights[3] - heights[0] - heights[1]) / 2,
        -ahead[2] * wheelbase
    };
    const double across[3] = {
        -ahead[2] * track,
        (heights[1] + heights[3] - heights[0] - heights[2]) / 2,
        ahead[0] * track
    };
    double up[3], right[3];
    unit(back);
    cross(back, across, up);
    unit(up);
    cross(up, back, right);

    const double matrix[16] = {
        right[0], right[1], right[2], 0,
        up[0], up[1], up[2], 0,
        back[0], back[1], back[2], 0,
        x - cameraX, y - cameraY, z - cameraZ, 1
    };

    glPushAttrib(
        GL_ENABLE_BIT | GL_CURRENT_BIT | GL_LIGHTING_BIT | GL_POLYGON_BIT
    );
    glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);

    // The model has no textures, so it is always lit to show its shape.
    glDisable(GL_TEXTURE_2D);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glEnable(GL_LIGHTING);
    glEnable(GL_LIGHT0);
    glEnable(GL_NORMALIZE);
    glEnable(GL_COLOR_MATERIAL);
    glColorMaterial(GL_FRONT_AND_BACK, GL_AMBIENT_AND_DIFFUSE);
    glPolygonMode(GL_FRONT_AND_BACK, wireframe ? GL_LINE : GL_FILL);

    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_NORMAL_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);

    glPushMatrix();
    glMultMatrixd(matrix);
    drawPart(parts[0]);

    for (int i = 0; i < 4; ++i) {
        const Part& wheel = parts[i + 1];
        glPushMatrix();
        glTranslatef(wheel.at[0], wheel.at[1], wheel.at[2]);
        if (i < 2)
            glRotated(steering * 180 / PI, 0, 1, 0);
        glRotated(wheelTurn[i] * 180 / PI, 1, 0, 0);
        drawPart(wheel);
        glPopMatrix();
    }

    glPopMatrix();
    glPopClientAttrib();
    glPopAttrib();
}

} // namespace car

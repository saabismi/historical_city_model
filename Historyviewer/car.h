#ifndef CAR_H_INCLUDED
#define CAR_H_INCLUDED

#include "common.h"

#include <string>
#include <vector>

// A car to drive around in, with the same model and driving as in the Godot
// viewer. There is no suspension and there are no collisions: the four
// wheels just follow the ground.

namespace car {

// The surfaces of one terrain tile that a car can stand on. Positions are
// metres east and south of the tile's north-west corner, and viewer heights.
class Ground {
public:
    Ground(double tileWidth, double tileHeight);

    void add(const float a[3], const float b[3], const float c[3]);
    void finish(); // Call after adding all triangles.

    // The first surface below top, or if there is none, the nearest one
    // above it. Returns false if there is no ground at all.
    bool height(double x, double z, double top, double& result) const;

private:
    int cell(double position) const;

    int columns, rows;
    std::vector<float> triangles; // Nine numbers for each.

    // Triangles that touch each cell, one cell after another.
    std::vector<unsigned int> cellStarts;
    std::vector<unsigned int> cellTriangles;
};

// Height of the ground at a point, looking down from a little above y.
typedef bool (*GroundHeight)(double x, double y, double z, double& result);

// What the driver does.
struct Controls {
    bool forward, back, left, right;
};

// Viewer coordinates: X east, Y up, Z south. Angles are in radians, and
// yaw grows clockwise from north, as for the camera.
extern bool driving;
extern double x, y, z; // Middle of the rear axle on the ground.

// Read the driving and camera values from an .ini file. If there is no file,
// one with the usual values is made. A missing or impossible value is
// replaced by the usual one.
void loadSettings(const std::string& filename);

// Read the model. Without it the viewer works, but there is no car.
bool initialize(const std::string& filename);
bool available();
void shutdown();

// Put the car on the ground below or above a point.
void enter(double atX, double atY, double atZ, double yaw);
void leave();

void update(double seconds, const Controls& controls, GroundHeight ground);

// The mouse turns the camera around the car and the wheel zooms. The
// movement is in pixels.
void turnCamera(int right, int down);
void zoomCamera(double steps);
void placeCamera(
    GroundHeight ground,
    double position[3],
    double& yaw,
    double& pitch
);

double speedKmh();

// The modelview matrix must hold only the camera rotation.
void render(double cameraX, double cameraY, double cameraZ, bool wireframe);

} // namespace car

#endif

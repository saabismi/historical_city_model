#ifndef COMMON_H_INCLUDED
#define COMMON_H_INCLUDED

// Code shared by the terrain, building, road and vegetation renderers:
// data file reading, visibility tests, textures and vertex buffers.

// Request Windows XP-compatible API declarations.
#define WINVER 0x0501
#define _WIN32_WINNT 0x0501
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <GL/gl.h>

#include <cstddef>
#include <fstream>
#include <string>

namespace common {

// Data files. Each function returns false when the file ends too early.
bool readBytes(std::ifstream& file, void* target, std::size_t bytes);
bool readLine(std::ifstream& file, std::string& line);
bool readNumber(std::ifstream& file, unsigned int& number);

bool fileExists(const std::string& filename);
bool finiteValue(double value);

// Folder of the running program, without a slash at the end.
std::string programFolder();

// Value in an .ini file, or an empty text if the file does not have it.
std::string iniText(
    const std::string& filename,
    const char* section,
    const char* key
);

// Turn a relative path from an index file into a Windows filename.
std::string joinPath(const std::string& folder, std::string relative);

// Lower-case filename without folder and extension. Index files use it to
// find the terrain tile that a data file belongs to.
std::string fileKey(const std::string& filename);

// Camera position in map coordinates, and the six view planes relative to
// the camera. Viewer axes are X east, Y up, Z south.
struct View {
    double easting;
    double elevation;
    double northing;
    double planes[6][4];
};

// Both functions take a box relative to the camera.
bool visibleBox(
    const double minimum[3],
    const double maximum[3],
    const double planes[6][4]
);
double boxDistanceSquared(
    const double minimum[3],
    const double maximum[3]
);

// Find the optional OpenGL features of the graphics card. Call once with a
// current OpenGL context. Everything works without them, only slower.
void initializeGraphics();

// Choose how textures loaded after this call are stored. Each halving makes
// them half as wide and high.
void setTextureOptions(int halvings, bool compress);

// Filter of repeating textures, also of those already loaded: 0 simple,
// 1 smooth between mipmaps, 2 and 3 also sharp at an angle.
void setTextureFilter(int filter);

void setVerticalSync(bool on);
bool texturesCompressed();

enum TextureUse {
    TEXTURE_REPEATING, // Walls, roofs, roads and ground.
    TEXTURE_CUTOUT     // Plant pictures with a transparent background.
};

// Load an uncompressed 32-bit bottom-origin TGA. Returns 0 on failure.
// transparent tells afterwards if the picture has see-through pixels.
GLuint loadTexture(
    const std::string& filename,
    TextureUse use,
    bool* transparent = 0
);

// Delete a texture and set its number to 0.
void deleteTexture(GLuint& texture);

// Geometry in graphics memory. Empty when the graphics card has no support
// for it; the caller then draws from ordinary memory.
//
// Use only on the main thread. Destroying an empty buffer is always safe.
class Buffer {
public:
    explicit Buffer(GLenum bufferTarget);
    ~Buffer();

    bool upload(const void* data, std::size_t bytes);
    void release();

    // Make OpenGL read from this buffer, or from ordinary memory if empty.
    void bind() const;
    void unbind() const;

    bool empty() const { return identifier == 0; }
    std::size_t bytes() const { return size; }

private:
    Buffer(const Buffer&);
    Buffer& operator=(const Buffer&);

    GLenum target;
    GLuint identifier;
    std::size_t size;
};

extern const GLenum VERTEX_BUFFER;
extern const GLenum INDEX_BUFFER;

bool buffersSupported();
std::size_t bufferBytes(); // Total of all buffers.

} // namespace common

#endif

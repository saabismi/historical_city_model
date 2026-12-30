#include "common.h"

#include <algorithm>
#include <cstring>
#include <sstream>
#include <vector>

namespace common {

// ---------------------------------------------------------------------------
// Data files
// ---------------------------------------------------------------------------

bool readBytes(std::ifstream& file, void* target, std::size_t bytes) {
    file.read((char*)target, (std::streamsize)bytes);
    return !!file;
}

// Accepts both Windows and Unix line endings.
bool readLine(std::ifstream& file, std::string& line) {
    if (!std::getline(file, line))
        return false;

    if (!line.empty() && line[line.size() - 1] == '\r')
        line.erase(line.size() - 1);

    return true;
}

bool readNumber(std::ifstream& file, unsigned int& number) {
    std::string line;
    if (!readLine(file, line))
        return false;

    std::istringstream input(line);
    return !!(input >> number);
}

bool fileExists(const std::string& filename) {
    DWORD attributes = GetFileAttributesA(filename.c_str());

    return attributes != INVALID_FILE_ATTRIBUTES
        && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool finiteValue(double value) {
    return value == value && value > -1e20 && value < 1e20;
}

std::string programFolder() {
    char name[MAX_PATH] = "";
    GetModuleFileNameA(0, name, MAX_PATH - 1);
    std::string result = name;
    std::string::size_type separator = result.find_last_of("\\/");
    return separator == std::string::npos
        ? "."
        : result.substr(0, separator);
}

std::string iniText(
    const std::string& filename,
    const char* section,
    const char* key
) {
    char text[MAX_PATH];
    GetPrivateProfileStringA(
        section, key, "", text, sizeof(text), filename.c_str()
    );
    return text;
}

std::string joinPath(const std::string& folder, std::string relative) {
    std::replace(relative.begin(), relative.end(), '/', '\\');
    return folder + "\\" + relative;
}

std::string fileKey(const std::string& filename) {
    std::string::size_type separator = filename.find_last_of("\\/");
    std::string result = separator == std::string::npos
        ? filename
        : filename.substr(separator + 1);

    for (std::size_t i = 0; i < result.size(); ++i) {
        if (result[i] >= 'A' && result[i] <= 'Z')
            result[i] = (char)(result[i] - 'A' + 'a');
    }

    std::string::size_type dot = result.find_last_of('.');
    if (dot != std::string::npos)
        result.erase(dot);

    return result;
}

// ---------------------------------------------------------------------------
// Visibility
// ---------------------------------------------------------------------------

bool visibleBox(
    const double minimum[3],
    const double maximum[3],
    const double planes[6][4]
) {
    for (int p = 0; p < 6; ++p) {
        double x = planes[p][0] >= 0 ? maximum[0] : minimum[0];
        double y = planes[p][1] >= 0 ? maximum[1] : minimum[1];
        double z = planes[p][2] >= 0 ? maximum[2] : minimum[2];

        if (planes[p][0] * x
            + planes[p][1] * y
            + planes[p][2] * z
            + planes[p][3] < 0) {
            return false;
        }
    }

    return true;
}

double boxDistanceSquared(
    const double minimum[3],
    const double maximum[3]
) {
    double result = 0;

    for (int axis = 0; axis < 3; ++axis) {
        double distance = std::max(
            minimum[axis],
            std::max(0.0, -maximum[axis])
        );
        result += distance * distance;
    }

    return result;
}

// ---------------------------------------------------------------------------
// Optional OpenGL features
// ---------------------------------------------------------------------------

// The Windows OpenGL headers stop at version 1.1.
const GLenum VERTEX_BUFFER = 0x8892; // GL_ARRAY_BUFFER_ARB
const GLenum INDEX_BUFFER = 0x8893;  // GL_ELEMENT_ARRAY_BUFFER_ARB

static const GLenum STATIC_DRAW = 0x88E4;     // GL_STATIC_DRAW_ARB
static const GLint COMPRESSED_RGB = 0x83F0;   // S3TC DXT1
static const GLint COMPRESSED_RGBA = 0x83F3;  // S3TC DXT5
static const GLenum ANISOTROPY = 0x84FE;      // GL_TEXTURE_MAX_ANISOTROPY_EXT
static const GLenum MAX_ANISOTROPY = 0x84FF;

typedef void (APIENTRY *GenBuffers)(GLsizei, GLuint*);
typedef void (APIENTRY *DeleteBuffers)(GLsizei, const GLuint*);
typedef void (APIENTRY *BindBuffer)(GLenum, GLuint);
typedef void (APIENTRY *BufferData)(
    GLenum, std::ptrdiff_t, const void*, GLenum
);

typedef BOOL (APIENTRY *SwapInterval)(int);

static GenBuffers genBuffers = 0;
static DeleteBuffers deleteBuffers = 0;
static BindBuffer bindBuffer = 0;
static BufferData bufferData = 0;
static SwapInterval swapInterval = 0;

static bool buffersAvailable = false;
static bool compressionAvailable = false;
static bool compressTextures = false;
static int textureHalvings = 0;
static int textureFilter = 1;
static float maximumAnisotropy = 1;
static std::vector<GLuint> repeatingTextures;
static std::size_t totalBufferBytes = 0;

// Compare complete names: one extension name can begin with another.
static bool hasExtension(const char* name) {
    const char* list = (const char*)glGetString(GL_EXTENSIONS);
    if (!list)
        return false;

    std::istringstream input(list);
    std::string word;
    while (input >> word) {
        if (word == name)
            return true;
    }

    return false;
}

void initializeGraphics() {
    if (hasExtension("GL_ARB_vertex_buffer_object")) {
        genBuffers = (GenBuffers)wglGetProcAddress("glGenBuffersARB");
        deleteBuffers =
            (DeleteBuffers)wglGetProcAddress("glDeleteBuffersARB");
        bindBuffer = (BindBuffer)wglGetProcAddress("glBindBufferARB");
        bufferData = (BufferData)wglGetProcAddress("glBufferDataARB");
    }

    buffersAvailable =
        genBuffers && deleteBuffers && bindBuffer && bufferData;

    compressionAvailable =
        hasExtension("GL_ARB_texture_compression")
        && hasExtension("GL_EXT_texture_compression_s3tc");

    if (hasExtension("GL_EXT_texture_filter_anisotropic"))
        glGetFloatv(MAX_ANISOTROPY, &maximumAnisotropy);

    // Null when the graphics driver does not have it.
    swapInterval = (SwapInterval)wglGetProcAddress("wglSwapIntervalEXT");
}

// ---------------------------------------------------------------------------
// Vertex buffers
// ---------------------------------------------------------------------------

Buffer::Buffer(GLenum bufferTarget)
    : target(bufferTarget), identifier(0), size(0) {}

Buffer::~Buffer() {
    release();
}

void Buffer::release() {
    if (!identifier)
        return;

    deleteBuffers(1, &identifier);
    totalBufferBytes -= size;
    identifier = 0;
    size = 0;
}

bool Buffer::upload(const void* data, std::size_t bytes) {
    release();

    if (!buffersAvailable || bytes == 0)
        return false;

    while (glGetError() != GL_NO_ERROR) {}

    genBuffers(1, &identifier);
    if (!identifier)
        return false;

    bindBuffer(target, identifier);
    bufferData(target, (std::ptrdiff_t)bytes, data, STATIC_DRAW);
    bindBuffer(target, 0);

    // The graphics card may be out of memory.
    if (glGetError() != GL_NO_ERROR) {
        deleteBuffers(1, &identifier);
        identifier = 0;
        return false;
    }

    size = bytes;
    totalBufferBytes += bytes;
    return true;
}

void Buffer::bind() const {
    if (buffersAvailable)
        bindBuffer(target, identifier);
}

void Buffer::unbind() const {
    if (buffersAvailable)
        bindBuffer(target, 0);
}

bool buffersSupported() {
    return buffersAvailable;
}

std::size_t bufferBytes() {
    return totalBufferBytes;
}

// ---------------------------------------------------------------------------
// Textures
// ---------------------------------------------------------------------------

void setVerticalSync(bool on) {
    if (swapInterval)
        swapInterval(on ? 1 : 0);
}

void setTextureOptions(int halvings, bool compress) {
    textureHalvings = halvings;
    compressTextures = compress;
}

// Set the filter of the texture that is bound now.
static void applyTextureFilter() {
    glTexParameteri(
        GL_TEXTURE_2D,
        GL_TEXTURE_MIN_FILTER,
        textureFilter > 0
            ? GL_LINEAR_MIPMAP_LINEAR
            : GL_LINEAR_MIPMAP_NEAREST
    );

    if (maximumAnisotropy > 1) {
        float anisotropy = 1;
        if (textureFilter == 2)
            anisotropy = std::min(4.0f, maximumAnisotropy);
        else if (textureFilter > 2)
            anisotropy = maximumAnisotropy;
        glTexParameterf(GL_TEXTURE_2D, ANISOTROPY, anisotropy);
    }
}

void setTextureFilter(int filter) {
    if (filter == textureFilter)
        return;

    textureFilter = filter;
    for (std::size_t i = 0; i < repeatingTextures.size(); ++i) {
        glBindTexture(GL_TEXTURE_2D, repeatingTextures[i]);
        applyTextureFilter();
    }
    glBindTexture(GL_TEXTURE_2D, 0);
}

void deleteTexture(GLuint& texture) {
    if (!texture)
        return;

    repeatingTextures.erase(
        std::remove(
            repeatingTextures.begin(), repeatingTextures.end(), texture
        ),
        repeatingTextures.end()
    );
    glDeleteTextures(1, &texture);
    texture = 0;
}

bool texturesCompressed() {
    return compressTextures && compressionAvailable;
}

// Halve an RGBA picture by averaging its pixels. Colours are weighted by
// opacity, so that the hidden colour of transparent pixels does not show at
// the edges of leaves.
static std::vector<unsigned char> halvePicture(
    const std::vector<unsigned char>& source,
    unsigned int width,
    unsigned int height
) {
    const unsigned int newWidth = std::max(1u, width / 2);
    const unsigned int newHeight = std::max(1u, height / 2);
    std::vector<unsigned char> result(
        (std::size_t)newWidth * newHeight * 4
    );

    for (unsigned int y = 0; y < newHeight; ++y) {
        const std::size_t top = (std::size_t)y * 2 * width;
        const std::size_t bottom = height > 1 ? top + width : top;

        for (unsigned int x = 0; x < newWidth; ++x) {
            const std::size_t left = x * 2;
            const std::size_t right = width > 1 ? left + 1 : left;

            const unsigned char* pixels[4] = {
                &source[(top + left) * 4],
                &source[(top + right) * 4],
                &source[(bottom + left) * 4],
                &source[(bottom + right) * 4]
            };
            unsigned char* target =
                &result[((std::size_t)y * newWidth + x) * 4];

            unsigned int alpha = 0;
            for (int k = 0; k < 4; ++k)
                alpha += pixels[k][3];
            target[3] = (unsigned char)((alpha + 2) / 4);

            for (int c = 0; c < 3; ++c) {
                unsigned int sum = 0;
                for (int k = 0; k < 4; ++k)
                    sum += pixels[k][c] * (alpha ? pixels[k][3] : 1);
                unsigned int weight = alpha ? alpha : 4;
                target[c] = (unsigned char)((sum + weight / 2) / weight);
            }
        }
    }

    return result;
}

GLuint loadTexture(
    const std::string& filename,
    TextureUse use,
    bool* transparent
) {
    std::ifstream file(filename.c_str(), std::ios::binary);
    if (!file)
        return 0;

    unsigned char header[18];
    if (!readBytes(file, header, sizeof(header)))
        return 0;

    unsigned int width = header[12] | (header[13] << 8);
    unsigned int height = header[14] | (header[15] << 8);

    // Exact format written by the Python generators: no image ID, no
    // palette, uncompressed 32-bit BGRA, bottom-left origin, eight alpha bits.
    if (header[0] != 0 || header[1] != 0 || header[2] != 2
        || header[16] != 32 || header[17] != 8
        || width == 0 || height == 0
        || width > 2048 || height > 2048) {
        return 0;
    }

    GLint supportedSize = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &supportedSize);

    std::vector<unsigned char> pixels((std::size_t)width * height * 4);
    if (!readBytes(file, &pixels[0], pixels.size()))
        return 0;

    // OpenGL 1.1 accepts RGBA; the TGA bytes are BGRA.
    bool opaque = true;
    for (std::size_t i = 0; i < pixels.size(); i += 4) {
        std::swap(pixels[i], pixels[i + 2]);
        if (pixels[i + 3] != 255)
            opaque = false;
    }
    if (transparent)
        *transparent = !opaque;

    // Sizes that are not powers of two work only on newer graphics cards.
    // The picture is made smaller if the settings ask for it or if it is too
    // large for the graphics card.
    int halvings = std::min(width, height) > 32 ? textureHalvings : 0;
    while (halvings-- > 0
           || width > (unsigned int)supportedSize
           || height > (unsigned int)supportedSize) {
        pixels = halvePicture(pixels, width, height);
        width = std::max(1u, width / 2);
        height = std::max(1u, height / 2);
    }

    GLuint texture = 0;
    glGenTextures(1, &texture);
    if (!texture)
        return 0;

    glBindTexture(GL_TEXTURE_2D, texture);
    glPixelStorei(GL_UNPACK_ALIGNMENT, 1);

    GLint wrap = use == TEXTURE_REPEATING ? GL_REPEAT : GL_CLAMP;
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, wrap);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);

    // Plants have ready-made pictures for each distance. Mipmaps would only
    // blur their leaves.
    const bool mipmaps = use == TEXTURE_REPEATING;
    if (mipmaps)
        applyTextureFilter();
    else
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);

    GLint format = GL_RGBA;
    if (texturesCompressed())
        format = opaque ? COMPRESSED_RGB : COMPRESSED_RGBA;

    // Clear earlier errors, so that this upload can be checked.
    while (glGetError() != GL_NO_ERROR) {}

    for (GLint level = 0; ; ++level) {
        glTexImage2D(
            GL_TEXTURE_2D, level, format,
            width, height, 0,
            GL_RGBA, GL_UNSIGNED_BYTE, &pixels[0]
        );

        if (!mipmaps || (width == 1 && height == 1))
            break;

        pixels = halvePicture(pixels, width, height);
        width = std::max(1u, width / 2);
        height = std::max(1u, height / 2);
    }

    if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1, &texture);
        return 0;
    }

    if (mipmaps)
        repeatingTextures.push_back(texture);
    return texture;
}

} // namespace common

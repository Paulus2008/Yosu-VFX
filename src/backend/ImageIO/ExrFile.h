#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

struct DeepImage;

// OpenEXR files, Qt-free: single and multi-part, scanlines and tiles, half and
// float. A file is a set of layers (AOVs); a layer is read alone, straight into
// the memory of the caller, and no other channel of the file is decoded.
//
// Colour: EXR pixels are scene-linear. `colorSpace` is the OCIO name of the
// pixels, kept in the header attribute "fx.colorSpace"; files of others have
// none, and the caller assumes its EXR default.
//
// Without OpenEXR (FX_WITH_OPENEXR undefined) every function returns false
// with an error; available() says which build this is.

struct ExrWindow {
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;

    bool operator==(const ExrWindow& o) const noexcept {
        return x == o.x && y == o.y && width == o.width && height == o.height;
    }
};

// Up to four channels that belong together, as red, green, blue and alpha.
struct ExrLayer {
    std::string name; // "" = the beauty, "depth", "diffuse" ...
    // Full names in the file; empty = not there. A single channel ("depth.Z")
    // stands in the first and is read into red, green and blue.
    std::array<std::string, 4> channels;
    int part = 0;
    // Distances, vectors, ids: numbers that no colour transform may touch.
    bool isData = false;
    // Of a deep part (any number of samples per pixel): read() delivers what a
    // camera sees of them, readDeep() the samples.
    bool isDeep = false;

    bool isSingle() const noexcept { return channels[1].empty() && channels[2].empty(); }
    // Letters of the channels, for menus: "Z", "XYZ", "RGBA".
    std::string letters() const;
    // What isData goes by where only the name is known ("depth", "normal" ...).
    static bool namesData(const std::string& layer);
};

struct ExrInfo {
    ExrWindow display; // the format
    ExrWindow data;    // where there are pixels, of all parts; may be larger (overscan)
    double pixelAspect = 1.0;
    int rateNumerator = 0; // framesPerSecond; 0 = not stated
    int rateDenominator = 1;
    std::string colorSpace;
    std::vector<ExrLayer> layers; // the beauty first, if there is one

    // What read() delivers: display and data window together.
    ExrWindow raster() const noexcept;
    const ExrLayer* find(const std::string& layer) const;
    bool hasDeep() const noexcept;
};

enum class ExrCompression : std::uint8_t { None, Zip, Piz, Dwaa }; // Dwaa: lossy

// One channel to write; `pixels` and the strides count floats.
struct ExrPlane {
    std::string channel;
    const float* pixels = nullptr;
    std::size_t pixelStride = 1;
    std::size_t rowStride = 0;
    bool half = false;
};

struct ExrPart {
    std::string name; // needed with more than one part
    std::vector<ExrPlane> planes;
    std::optional<ExrCompression> compression; // else that of the options
};

struct ExrWriteOptions {
    ExrCompression compression = ExrCompression::Zip;
    ExrWindow data;    // of the planes
    ExrWindow display; // empty = the data window
    double pixelAspect = 1.0;
    int rateNumerator = 0;
    int rateDenominator = 1;
    std::string colorSpace;
    std::vector<std::pair<std::string, std::string>> texts; // more header attributes
};

namespace ExrFile {

bool available() noexcept;
// Paths are UTF-8 (OpenEXR opens them through the wide Windows API).
// The header only: no pixels are decoded.
bool info(const std::string& path, ExrInfo* info, std::string* error);
// `layer` of the file as interleaved RGBA floats, as stored (colours are
// premultiplied), over info.raster(): zero where there are no pixels, alpha 1
// where the layer has none. `rowFloats`: from one row to the next.
bool read(const std::string& path, const std::string& layer, float* rgba, std::size_t rowFloats, std::string* error);
bool read(const std::string& path, const ExrInfo& info, const ExrLayer& layer, float* rgba, std::size_t rowFloats,
          std::string* error);
// What the header says about the names in Cryptomatte `set`: the manifest (JSON)
// itself, or the name of the file that holds it. Both empty: nothing.
bool cryptoManifest(const std::string& path, const std::string& set, std::string* manifest, std::string* file, std::string* error);
// The samples of the first deep part (scanlines or tiles) over info.raster(), each pixel
// front to back (channels R G B A Z ZBack). They are decoded where they stay.
bool readDeep(const std::string& path, const ExrInfo& info, DeepImage* image, std::string* error);
// A deep scanline file as Houdini, Nuke, Arnold and RenderMan read it: R G B A
// as halves times alpha, Z and ZBack as floats.
bool writeDeep(const std::string& path, const DeepImage& image, const ExrWriteOptions& options, std::string* error);
// Premultiplied (as EXR stores colours) -> straight (as the program works).
void toStraight(float* rgba, std::size_t pixels) noexcept;
bool write(const std::string& path, const std::vector<ExrPart>& parts, const ExrWriteOptions& options,
           std::string* error);

} // namespace ExrFile

// A file written part by part, so a frame of many layers never has to be in
// memory as a whole. Used again for the next file, it keeps its memory.
class ExrWriter final {
public:
    ExrWriter();
    ~ExrWriter();
    ExrWriter(const ExrWriter&) = delete;
    ExrWriter& operator=(const ExrWriter&) = delete;

    // `parts` say names and channels; their pixels are not read yet.
    bool open(const std::string& path, const std::vector<ExrPart>& parts, const ExrWriteOptions& options, std::string* error);
    // The pixels of the next part, in the order of open(). Float planes are
    // read where they are; the file is closed after the last one.
    bool write(const ExrPart& part, std::string* error);
    // Closes an unfinished file (which cannot be read then).
    void close() noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};

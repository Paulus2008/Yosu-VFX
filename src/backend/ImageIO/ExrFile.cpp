#include "ExrFile.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Deep/DeepImage.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <limits>
#include <iterator>
#include <stdexcept>
#include <utility>

#ifdef FX_WITH_OPENEXR
#include <Imath/half.h>
#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfDeepFrameBuffer.h>
#include <OpenEXR/ImfDeepScanLineInputPart.h>
#include <OpenEXR/ImfDeepScanLineOutputFile.h>
#include <OpenEXR/ImfDeepTiledInputPart.h>
#include <OpenEXR/ImfFrameBuffer.h>
#include <OpenEXR/ImfHeader.h>
#include <OpenEXR/ImfInputPart.h>
#include <OpenEXR/ImfMultiPartInputFile.h>
#include <OpenEXR/ImfMultiPartOutputFile.h>
#include <OpenEXR/ImfOutputFile.h>
#include <OpenEXR/ImfOutputPart.h>
#include <OpenEXR/ImfPartType.h>
#include <OpenEXR/ImfRationalAttribute.h>
#include <OpenEXR/ImfStandardAttributes.h>
#include <OpenEXR/ImfStringAttribute.h>
#include <OpenEXR/ImfThreading.h>
#include <exception>
#include <mutex>
#include <thread>
#endif

namespace {

std::string lower(std::string text) {
    std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return text;
}

// "diffuse.R" -> "diffuse", "R"
std::array<std::string, 2> splitName(const std::string& channel) {
    const auto dot = channel.rfind('.');
    return dot == std::string::npos ? std::array<std::string, 2>{"", channel}
                                    : std::array<std::string, 2>{channel.substr(0, dot), channel.substr(dot + 1)};
}

} // namespace

std::string ExrLayer::letters() const {
    std::string result;
    for (const std::string& channel : channels) {
        if (!channel.empty()) {
            result += static_cast<char>(std::toupper(static_cast<unsigned char>(splitName(channel)[1].front())));
        }
    }
    return result;
}

bool ExrLayer::namesData(const std::string& layer) {
    const std::string name = lower(splitName(layer)[1]);
    static constexpr const char* Exact[] = {"z", "n", "p", "id", "uv", "st", "pos"};
    static constexpr const char* Within[] = {"depth",  "normal", "position", "velocity", "motion",  "vector",
                                             "crypto", "stmap",  "objectid", "mask",     "uvpass", "forward", "backward",
                                             "occlusion"};
    return std::find(std::begin(Exact), std::end(Exact), name) != std::end(Exact) ||
           std::any_of(std::begin(Within), std::end(Within),
                       [&](const char* word) { return name.find(word) != std::string::npos; });
}

ExrWindow ExrInfo::raster() const noexcept {
    const int x = std::min(display.x, data.x);
    const int y = std::min(display.y, data.y);
    return {x, y, std::max(display.x + display.width, data.x + data.width) - x,
            std::max(display.y + display.height, data.y + data.height) - y};
}

const ExrLayer* ExrInfo::find(const std::string& layer) const {
    const auto found = std::find_if(layers.begin(), layers.end(), [&](const ExrLayer& entry) { return entry.name == layer; });
    if (found != layers.end()) {
        return &*found;
    }
    // A file of a single AOV has no beauty: that AOV is what it shows.
    return layer.empty() && !layers.empty() ? &layers.front() : nullptr;
}

bool ExrFile::read(const std::string& path, const std::string& layer, float* rgba, std::size_t rowFloats,
                   std::string* error) {
    ExrInfo header;
    if (!info(path, &header, error)) {
        return false;
    }
    const ExrLayer* found = header.find(layer);
    if (!found) {
        if (error) *error = "The file has no layer '" + layer + "'.";
        return false;
    }
    return read(path, header, *found, rgba, rowFloats, error);
}

void ExrFile::toStraight(float* rgba, std::size_t pixels) noexcept {
    for (float* pixel = rgba; pixel != rgba + pixels * 4; pixel += 4) {
        if (pixel[3] > 0.0F && pixel[3] < 1.0F) {
            pixel[0] /= pixel[3];
            pixel[1] /= pixel[3];
            pixel[2] /= pixel[3];
        }
    }
}

bool ExrInfo::hasDeep() const noexcept {
    return std::any_of(layers.begin(), layers.end(), [](const ExrLayer& layer) { return layer.isDeep; });
}

#ifdef FX_WITH_OPENEXR

// OpenEXR 4 names its namespace Imf itself; the alias keeps 3.x working.
namespace exr = OPENEXR_IMF_NAMESPACE;

namespace {

constexpr const char* ColorSpaceAttribute = "fx.colorSpace";

// Channels are decoded on OpenEXR's own threads. They leave room for the
// decoders of other layers and the program itself.
void startThreads() {
    static std::once_flag once;
    std::call_once(once, [] {
        exr::setGlobalThreadCount(std::clamp(static_cast<int>(std::thread::hardware_concurrency()) / 2, 1, 16));
    });
}

ExrWindow windowOf(const IMATH_NAMESPACE::Box2i& box) {
    return {box.min.x, box.min.y, box.max.x - box.min.x + 1, box.max.y - box.min.y + 1};
}

IMATH_NAMESPACE::Box2i boxOf(const ExrWindow& window) {
    return {{window.x, window.y}, {window.x + window.width - 1, window.y + window.height - 1}};
}

// Place of a channel in its layer by the last part of its name, -1: none.
int placeOf(const std::string& leaf) {
    static constexpr const char* Names[][4] = {{"r", "red", "x", "u"}, {"g", "green", "y", "v"},
                                               {"b", "blue", "z", ""}, {"a", "alpha", "w", ""}};
    const std::string name = lower(leaf);
    for (int place = 0; place < 4; ++place) {
        if (std::find(std::begin(Names[place]), std::end(Names[place]), name) != std::end(Names[place])) {
            return place;
        }
    }
    return -1;
}

// The channels of one part, put together to layers.
void addLayers(const exr::Header& header, int part, bool multiPart, std::vector<ExrLayer>* layers) {
    struct Entry {
        std::string layer;
        std::string channel;
        std::string leaf;
    };
    std::vector<Entry> entries;
    const std::string partName = multiPart && header.hasName() ? header.name() : std::string();
    const std::string partLower = lower(partName);
    const bool beautyPart = part == 0 || partLower == "rgba" || partLower == "rgb" || partLower == "beauty";
    for (auto it = header.channels().begin(); it != header.channels().end(); ++it) {
        if (it.channel().xSampling != 1 || it.channel().ySampling != 1) {
            continue; // the chroma of luma/chroma files
        }
        const std::string channel = it.name();
        auto [layer, leaf] = splitName(channel);
        if (layer.empty()) {
            const std::string name = lower(leaf);
            if (!beautyPart) {
                layer = partName;
            } else if (name == "z") {
                layer = "depth";
            } else if (placeOf(leaf) < 0) {
                layer = leaf;
            }
        } else if (lower(layer) == "rgba" || lower(layer) == "rgb") {
            layer.clear();
        }
        entries.push_back({std::move(layer), channel, std::move(leaf)});
    }
    std::vector<ExrLayer> found;
    for (const Entry& entry : entries) {
        if (std::any_of(found.begin(), found.end(), [&](const ExrLayer& layer) { return layer.name == entry.layer; })) {
            continue;
        }
        ExrLayer layer;
        layer.name = entry.layer;
        layer.part = part;
        std::vector<const Entry*> others; // names that say no place
        int members = 0;
        bool axes = false;
        for (const Entry& member : entries) {
            if (member.layer != entry.layer) {
                continue;
            }
            ++members;
            const int place = placeOf(member.leaf);
            axes = axes || std::string("xyzuvw").find(lower(member.leaf)) != std::string::npos;
            if (place >= 0 && layer.channels[static_cast<std::size_t>(place)].empty()) {
                layer.channels[static_cast<std::size_t>(place)] = member.channel;
            } else {
                others.push_back(&member);
            }
        }
        for (const Entry* other : others) {
            const auto free = std::find(layer.channels.begin(), layer.channels.end(), std::string());
            if (free != layer.channels.end()) {
                *free = other->channel;
            }
        }
        if (members == 1) {
            std::swap(layer.channels[0], *std::find_if(layer.channels.begin(), layer.channels.end(),
                                                       [](const std::string& name) { return !name.empty(); }));
        }
        layer.isData = !layer.name.empty() && (axes || (members == 1 && layer.name != "Y") || ExrLayer::namesData(layer.name));
        // The same name in another part (stereo views): told apart by the part.
        if (std::any_of(layers->begin(), layers->end(), [&](const ExrLayer& known) { return known.name == layer.name; })) {
            layer.name = partName + (layer.name.empty() ? "" : "." + layer.name);
        }
        found.push_back(std::move(layer));
    }
    layers->insert(layers->end(), found.begin(), found.end());
}

bool isDeepTiled(const exr::Header& header) { return header.hasType() && header.type() == exr::DEEPTILE; }
bool isDeep(const exr::Header& header) { return isDeepTiled(header) || (header.hasType() && header.type() == exr::DEEPSCANLINE); }

// Layers of numbers of deep samples (DeepNumbers), by the names renderers give them.
struct NumbersLayer {
    const char* name; // ours
    const char* others[2];
    int count;
    int first; // of FlatNumbers
};
constexpr NumbersLayer NumbersLayers[] = {{"normal", {"normal", "N"}, 3, 0}, {"velocity", {"velocity", "motion"}, 2, 3}, {"position", {"position", "P"}, 3, 5}};
constexpr int FlatNumbers = 8; // as floats in a file
constexpr char Axes[] = "XYZ";

// The channel of an axis in the file; empty: it has none.
std::string channelOf(const exr::Header& header, const NumbersLayer& layer, int axis) {
    for (const char* other : layer.others) {
        const std::string name = std::string(other) + "." + Axes[axis];
        if (header.channels().findChannel(name)) {
            return name;
        }
    }
    return {};
}
void pack(const float* flat, DeepNumbers* out) {
    out->setNormal({flat[0], flat[1], flat[2]});
    out->setVelocity(flat[3], flat[4]);
    if (flat[5] != 0.0F || flat[6] != 0.0F || flat[7] != 0.0F) {
        out->setPosition({flat[5], flat[6], flat[7]});
    }
}
void unpack(const DeepNumbers& numbers, float* flat) {
    const Vec3 normal = numbers.normalAt().value_or(Vec3{0.0F, 0.0F, 0.0F});
    const auto velocity = numbers.velocityAt().value_or(std::array<float, 2>{0.0F, 0.0F});
    const Vec3 position = numbers.positionAt().value_or(Vec3{0.0F, 0.0F, 0.0F});
    const float all[FlatNumbers] = {normal.x, normal.y, normal.z, velocity[0], velocity[1], position.x, position.y, position.z};
    std::copy(std::begin(all), std::end(all), flat);
}

// What a deep part shows: its picture, and of the nearest sample the distance and what
// it knows besides.
void addDeepLayers(const exr::Header& header, int part, std::vector<ExrLayer>* layers) {
    const auto has = [&header](const char* name) { return header.channels().findChannel(name) != nullptr; };
    const auto isKnown = [layers](const char* name) {
        return std::any_of(layers->begin(), layers->end(), [name](const ExrLayer& layer) { return layer.name == name; });
    };
    ExrLayer layer;
    layer.part = part;
    layer.isDeep = true;
    if (!isKnown("") && (has("R") || has("G") || has("B") || has("A"))) {
        layer.channels = {"R", "G", "B", "A"};
        layers->push_back(layer);
    }
    if (!isKnown("depth") && has("Z")) {
        layer.name = "depth";
        layer.channels = {"Z", "", "", ""};
        layer.isData = true;
        layers->push_back(layer);
    }
    for (const NumbersLayer& numbers : NumbersLayers) {
        if (isKnown(numbers.name) || channelOf(header, numbers, 0).empty()) {
            continue;
        }
        layer.name = numbers.name;
        layer.isData = true;
        layer.channels = {"", "", "", ""};
        for (int axis = 0; axis < numbers.count; ++axis) {
            layer.channels[static_cast<std::size_t>(axis)] = channelOf(header, numbers, axis);
        }
        layers->push_back(layer);
    }
}

// Rows of a deep part at a time: OpenEXR wants an address per pixel and channel.
constexpr int DeepRows = 64;

struct DeepChannel {
    const char* name;
    exr::PixelType type;
    std::size_t offset; // in DeepSample
    double missing;
};
constexpr std::size_t FrontAt = offsetof(DeepSample, front);
constexpr std::size_t BackAt = offsetof(DeepSample, back);
constexpr DeepChannel DeepChannels[] = {{"R", exr::HALF, 0, 0.0}, {"G", exr::HALF, 2, 0.0},
                                        {"B", exr::HALF, 4, 0.0}, {"A", exr::HALF, 6, 1.0},
                                        {"Z", exr::FLOAT, FrontAt, 0.0}, {"ZBack", exr::FLOAT, BackAt, 0.0}};
static_assert(sizeof(half) == sizeof(DeepSample::rgba[0]));

// Address of the pixel (0, 0) of an array whose first entry is (x, y).
template <typename T>
char* originOf(T* first, int x, int y, int width) {
    return reinterpret_cast<char*>(first) -
           (static_cast<std::ptrdiff_t>(y) * width + x) * static_cast<std::ptrdiff_t>(sizeof(T));
}

// Numbers a file may hold but no renderer can use.
void tidy(DeepImage* image) {
    parallelFor(static_cast<int>(image->samples.size() / 4096 + 1), [image](int begin, int end) {
        const std::size_t last = std::min(image->samples.size(), static_cast<std::size_t>(end) * 4096);
        for (std::size_t i = static_cast<std::size_t>(begin) * 4096; i < last; ++i) {
            DeepSample& sample = image->samples[i];
            sample.front = std::isfinite(sample.front) ? std::min(sample.front, DeepFar) : DeepFar;
            sample.back = std::isfinite(sample.back) ? std::clamp(sample.back, sample.front, DeepFar) : sample.front;
            for (std::uint16_t& half : sample.rgba) {
                constexpr std::uint16_t Infinite = 0x7C00; // and beyond it what is no number
                const std::uint16_t size = half & 0x7FFF;
                half = size < Infinite ? half : size == Infinite ? static_cast<std::uint16_t>(half - 1) : std::uint16_t(0);
            }
            constexpr std::uint16_t One = 0x3C00;
            std::uint16_t& alpha = sample.rgba[3];
            alpha = alpha >= 0x8000 ? std::uint16_t(0) : std::min(alpha, One);
        }
    });
    image->sort();
}

// A deep part in scanlines or in tiles, read by rows.
class DeepPart final {
public:
    DeepPart(exr::MultiPartInputFile& file, int number) : header_(file.header(number)) {
        if (isDeepTiled(header_)) {
            tiles_ = std::make_unique<exr::DeepTiledInputPart>(file, number);
            rows_ = static_cast<int>(tiles_->tileYSize()) * std::max(1, DeepRows / static_cast<int>(tiles_->tileYSize()));
        } else {
            lines_ = std::make_unique<exr::DeepScanLineInputPart>(file, number);
        }
    }
    const exr::Header& header() const { return header_; }
    // Rows to read at a time, from the first one on.
    int rows() const { return rows_; }
    // How many samples each pixel has; `buffer` says where that goes.
    void readCounts(const exr::DeepFrameBuffer& buffer) {
        const auto& window = header_.dataWindow();
        if (tiles_) {
            tiles_->setFrameBuffer(buffer);
            tiles_->readPixelSampleCounts(0, tiles_->numXTiles(0) - 1, 0, tiles_->numYTiles(0) - 1, 0);
        } else {
            lines_->setFrameBuffer(buffer);
            lines_->readPixelSampleCounts(window.min.y, window.max.y);
        }
    }
    void read(const exr::DeepFrameBuffer& buffer, int first, int last) {
        if (tiles_) {
            const int top = header_.dataWindow().min.y;
            const int high = static_cast<int>(tiles_->tileYSize());
            tiles_->setFrameBuffer(buffer);
            tiles_->readTiles(0, tiles_->numXTiles(0) - 1, (first - top) / high, (last - top) / high, 0);
        } else {
            lines_->setFrameBuffer(buffer);
            lines_->readPixels(first, last);
        }
    }

private:
    const exr::Header& header_;
    std::unique_ptr<exr::DeepTiledInputPart> tiles_; // the first level of it
    std::unique_ptr<exr::DeepScanLineInputPart> lines_;
    int rows_ = DeepRows;
};

void readDeepPart(exr::MultiPartInputFile& file, const ExrWindow& raster, DeepImage* image) {
    int number = 0;
    while (number < file.parts() && !isDeep(file.header(number))) {
        ++number;
    }
    if (number == file.parts()) {
        throw std::runtime_error("The file has no deep picture.");
    }
    DeepPart part(file, number);
    const ExrWindow data = windowOf(part.header().dataWindow());
    const auto width = static_cast<std::size_t>(data.width);
    std::vector<unsigned int> counts(width * static_cast<std::size_t>(data.height));
    const exr::Slice countSlice(exr::UINT, originOf(counts.data(), data.x, data.y, data.width), sizeof(unsigned int),
                                sizeof(unsigned int) * width);
    exr::DeepFrameBuffer head;
    head.insertSampleCountSlice(countSlice);
    part.readCounts(head);

    image->width = raster.width;
    image->height = raster.height;
    image->offsets.assign(image->pixels() + 1, 0);
    const int left = data.x - raster.x;
    const int top = data.y - raster.y;
    const auto placeOfPixel = [&](int x, int y) { // -1: not in the raster (a sequence whose window grows)
        const bool inside = x + left >= 0 && x + left < raster.width && y + top >= 0 && y + top < raster.height;
        return inside ? static_cast<std::ptrdiff_t>(y + top) * raster.width + x + left : std::ptrdiff_t(-1);
    };
    std::uint64_t outside = 0;
    for (int y = 0; y < data.height; ++y) {
        for (int x = 0; x < data.width; ++x) {
            const unsigned int count = counts[static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x)];
            const std::ptrdiff_t place = placeOfPixel(x, y);
            if (place >= 0) {
                image->offsets[static_cast<std::size_t>(place)] = count;
            } else {
                outside += count;
            }
        }
    }
    std::uint64_t total = 0;
    for (std::uint32_t& entry : image->offsets) {
        total += std::exchange(entry, static_cast<std::uint32_t>(total));
        if (total > std::numeric_limits<std::uint32_t>::max()) {
            throw std::runtime_error("The file has more deep samples than fit.");
        }
    }
    image->samples.resize(static_cast<std::size_t>(total + outside)); // those outside behind all others, then dropped

    const bool hasBack = part.header().channels().findChannel("ZBack") != nullptr;
    std::array<std::string, FlatNumbers> numbered; // their channels
    for (const NumbersLayer& layer : NumbersLayers) {
        for (int axis = 0; axis < layer.count; ++axis) {
            numbered[static_cast<std::size_t>(layer.first + axis)] = channelOf(part.header(), layer, axis);
        }
    }
    const bool hasNumbers = std::any_of(numbered.begin(), numbered.end(), [](const std::string& name) { return !name.empty(); });
    if (hasNumbers) {
        image->numbers.assign(static_cast<std::size_t>(total), {});
    }
    const auto most = static_cast<std::size_t>(part.rows());
    std::vector<char*> addresses(width * most * std::size(DeepChannels));
    std::vector<char*> numbersAt(hasNumbers ? width * most * FlatNumbers : 0);
    std::vector<float> flat; // the numbers of the rows that are read
    std::size_t next = static_cast<std::size_t>(total);
    for (int row = 0; row < data.height; row += part.rows()) {
        const int rows = std::min(part.rows(), data.height - row);
        const std::size_t firstCount = static_cast<std::size_t>(row) * width;
        const std::size_t lastCount = firstCount + static_cast<std::size_t>(rows) * width;
        if (hasNumbers) {
            std::size_t samples = 0;
            for (std::size_t at = firstCount; at < lastCount; ++at) {
                samples += counts[at];
            }
            flat.assign(samples * FlatNumbers, 0.0F);
            std::size_t before = 0;
            for (std::size_t at = firstCount; at < lastCount; ++at) {
                for (std::size_t c = 0; c < FlatNumbers; ++c) {
                    numbersAt[c * most * width + at - firstCount] = reinterpret_cast<char*>(flat.data() + before * FlatNumbers + c);
                }
                before += counts[at];
            }
        }
        for (int y = row; y < row + rows; ++y) {
            for (int x = 0; x < data.width; ++x) {
                const std::ptrdiff_t place = placeOfPixel(x, y);
                const std::size_t at = static_cast<std::size_t>(y) * width + static_cast<std::size_t>(x);
                const std::size_t first = place >= 0 ? image->offsets[static_cast<std::size_t>(place)] : next;
                next += place >= 0 ? 0 : counts[at];
                char* const sample = reinterpret_cast<char*>(image->samples.data() + first);
                for (std::size_t c = 0; c < std::size(DeepChannels); ++c) {
                    addresses[(c * most + static_cast<std::size_t>(y - row)) * width + static_cast<std::size_t>(x)] =
                        sample + DeepChannels[c].offset;
                }
            }
        }
        exr::DeepFrameBuffer buffer;
        buffer.insertSampleCountSlice(countSlice);
        for (std::size_t c = 0; c < std::size(DeepChannels); ++c) {
            const DeepChannel& channel = DeepChannels[c];
            if (channel.offset == BackAt && !hasBack) {
                continue;
            }
            buffer.insert(channel.name, exr::DeepSlice(channel.type,
                                                       originOf(addresses.data() + c * most * width, data.x, data.y + row, data.width),
                                                       sizeof(char*), sizeof(char*) * width, sizeof(DeepSample), 1, 1,
                                                       channel.missing));
        }
        for (std::size_t c = 0; hasNumbers && c < FlatNumbers; ++c) {
            if (!numbered[c].empty()) {
                buffer.insert(numbered[c], exr::DeepSlice(exr::FLOAT, originOf(numbersAt.data() + c * most * width, data.x, data.y + row, data.width),
                                                          sizeof(char*), sizeof(char*) * width, FlatNumbers * sizeof(float)));
            }
        }
        part.read(buffer, data.y + row, data.y + row + rows - 1);
        const float* from = flat.data();
        for (std::size_t at = firstCount; hasNumbers && at < lastCount; ++at) {
            const std::ptrdiff_t place = placeOfPixel(static_cast<int>(at % width), static_cast<int>(at / width));
            for (unsigned int i = 0; i < counts[at]; ++i, from += FlatNumbers) {
                if (place >= 0) {
                    pack(from, &image->numbers[image->offsets[static_cast<std::size_t>(place)] + i]);
                }
            }
        }
    }
    image->samples.resize(static_cast<std::size_t>(total));
    if (!hasBack) {
        for (DeepSample& sample : image->samples) {
            sample.back = sample.front;
        }
    }
    tidy(image);
}

// `layer` of a deep part as a flat picture.
void flattenPart(exr::MultiPartInputFile& file, const ExrLayer& layer, const ExrWindow& raster, float* rgba, std::size_t rowFloats) {
    DeepImage image;
    readDeepPart(file, raster, &image);
    const auto numbered = std::find_if(std::begin(NumbersLayers), std::end(NumbersLayers), [&](const NumbersLayer& entry) { return layer.name == entry.name; });
    parallelFor(image.height, [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            float* pixel = rgba + static_cast<std::size_t>(y) * rowFloats;
            for (int x = 0; x < image.width; ++x, pixel += 4) {
                float distance = 0.0F;
                const std::size_t at = static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) + static_cast<std::size_t>(x);
                if (numbered != std::end(NumbersLayers)) {
                    std::fill(pixel, pixel + 4, 0.0F);
                    for (std::uint32_t i = image.offsets[at]; i < image.offsets[at + 1] && !image.numbers.empty(); ++i) {
                        if (image.samples[i].rgba[3] != 0) { // the nearest that is there
                            float all[FlatNumbers];
                            unpack(image.numbers[i], all);
                            std::copy_n(all + numbered->first, numbered->count, pixel);
                            pixel[3] = 1.0F;
                            break;
                        }
                    }
                    continue;
                }
                image.flatten(at, pixel, &distance);
                if (layer.isData) {
                    std::fill(pixel, pixel + 3, distance);
                    pixel[3] = distance > 0.0F ? 1.0F : 0.0F;
                }
            }
        }
    });
}

// The pixels of `layer` into `rgba`, which covers `raster` and holds at least
// the data window of the part.
void readPart(exr::InputPart& part, const ExrLayer& layer, const ExrWindow& data, const ExrWindow& raster, float* rgba,
              std::size_t rowFloats) {
    const int left = data.x - raster.x;
    const int top = data.y - raster.y;
    // Around the pixels: nothing. The memory is recycled.
    const auto width = static_cast<std::size_t>(raster.width) * 4;
    for (int y = 0; y < raster.height; ++y) {
        float* row = rgba + static_cast<std::size_t>(y) * rowFloats;
        const bool inside = y >= top && y < top + data.height;
        std::fill(row, row + (inside ? static_cast<std::size_t>(left) * 4 : width), 0.0F);
        if (inside) {
            std::fill(row + static_cast<std::size_t>(left + data.width) * 4, row + width, 0.0F);
        }
    }
    const std::size_t pixelBytes = 4 * sizeof(float);
    const std::size_t rowBytes = rowFloats * sizeof(float);
    // OpenEXR addresses pixels by their place in the format.
    char* origin = reinterpret_cast<char*>(rgba) -
                   static_cast<std::ptrdiff_t>(raster.x) * static_cast<std::ptrdiff_t>(pixelBytes) -
                   static_cast<std::ptrdiff_t>(raster.y) * static_cast<std::ptrdiff_t>(rowBytes);
    exr::FrameBuffer buffer;
    for (std::size_t c = 0; c < 4; ++c) {
        // A channel that is not there is filled by OpenEXR.
        const std::string name = layer.channels[c].empty() ? "fx.none." + std::to_string(c) : layer.channels[c];
        buffer.insert(name, exr::Slice(exr::FLOAT, origin + c * sizeof(float), pixelBytes, rowBytes, 1, 1, c == 3 ? 1.0 : 0.0));
    }
    part.setFrameBuffer(buffer);
    part.readPixels(data.y, data.y + data.height - 1);
    if (layer.isSingle()) {
        for (int y = top; y < top + data.height; ++y) {
            float* pixel = rgba + static_cast<std::size_t>(y) * rowFloats + static_cast<std::size_t>(left) * 4;
            for (int x = 0; x < data.width; ++x, pixel += 4) {
                pixel[1] = pixel[2] = pixel[0];
            }
        }
    }
}

// `layer` where this file has it: a picture of a sequence may be stored in
// other parts, or under other channels, than the first one.
ExrLayer layerIn(const exr::MultiPartInputFile& file, const ExrLayer& layer) {
    const auto isThere = [&] {
        const exr::ChannelList& channels = file.header(layer.part).channels();
        return std::all_of(layer.channels.begin(), layer.channels.end(), [&channels](const std::string& name) {
            return name.empty() || channels.findChannel(name) != nullptr;
        });
    };
    if (layer.part < file.parts() && isThere()) {
        return layer;
    }
    std::vector<ExrLayer> layers;
    for (int part = 0; part < file.parts(); ++part) {
        if (isDeep(file.header(part))) {
            addDeepLayers(file.header(part), part, &layers);
        } else {
            addLayers(file.header(part), part, file.parts() > 1, &layers);
        }
    }
    const auto found = std::find_if(layers.begin(), layers.end(), [&layer](const ExrLayer& other) { return other.name == layer.name; });
    if (found == layers.end()) {
        throw std::runtime_error("The file has no layer \"" + layer.name + "\".");
    }
    return *found;
}

// Windows, rate and colour space of a file to write.
exr::Header headerOf(const ExrWriteOptions& options) {
    const ExrWindow& display = options.display.width > 0 ? options.display : options.data;
    exr::Header header(boxOf(display), boxOf(options.data), static_cast<float>(options.pixelAspect));
    if (options.rateNumerator > 0) {
        exr::addFramesPerSecond(header, exr::Rational(options.rateNumerator, static_cast<unsigned int>(options.rateDenominator)));
    }
    if (!options.colorSpace.empty()) {
        header.insert(ColorSpaceAttribute, exr::StringAttribute(options.colorSpace));
    }
    for (const auto& [name, value] : options.texts) {
        header.insert(name, exr::StringAttribute(value));
    }
    return header;
}

template <typename Work>
bool guarded(std::string* error, Work work) {
    try {
        startThreads();
        work();
        return true;
    } catch (const std::exception& exception) {
        if (error) *error = exception.what();
        return false;
    }
}

} // namespace

bool ExrFile::available() noexcept { return true; }

bool ExrFile::info(const std::string& path, ExrInfo* info, std::string* error) {
    return guarded(error, [&] {
        exr::MultiPartInputFile file(path.c_str());
        ExrInfo result;
        const exr::Header& first = file.header(0);
        result.display = windowOf(first.displayWindow());
        result.pixelAspect = first.pixelAspectRatio() > 0.0F ? first.pixelAspectRatio() : 1.0;
        if (exr::hasFramesPerSecond(first) && exr::framesPerSecond(first).n > 0 && exr::framesPerSecond(first).d > 0) {
            result.rateNumerator = exr::framesPerSecond(first).n;
            result.rateDenominator = static_cast<int>(exr::framesPerSecond(first).d);
        }
        if (const auto* attribute = first.findTypedAttribute<exr::StringAttribute>(ColorSpaceAttribute)) {
            result.colorSpace = attribute->value();
        }
        for (int part = 0; part < file.parts(); ++part) {
            const exr::Header& header = file.header(part);
            const ExrWindow data = windowOf(header.dataWindow());
            ExrInfo both;
            both.display = result.data;
            both.data = data;
            result.data = result.layers.empty() ? data : both.raster();
            if (isDeep(header)) {
                addDeepLayers(header, part, &result.layers);
            } else {
                addLayers(header, part, file.parts() > 1, &result.layers);
            }
        }
        if (result.layers.empty()) {
            throw std::runtime_error("The EXR file has no readable layer.");
        }
        std::stable_partition(result.layers.begin(), result.layers.end(),
                              [](const ExrLayer& layer) { return layer.name.empty(); });
        *info = std::move(result);
    });
}

bool ExrFile::cryptoManifest(const std::string& path, const std::string& set, std::string* manifest, std::string* besides, std::string* error) {
    return guarded(error, [&] {
        exr::MultiPartInputFile file(path.c_str());
        // cryptomatte/<key>/name says whose the other attributes with this key are.
        const std::string prefix = "cryptomatte/";
        for (int part = 0; part < file.parts(); ++part) {
            const exr::Header& header = file.header(part);
            for (auto attribute = header.begin(); attribute != header.end(); ++attribute) {
                const std::string name = attribute.name();
                const std::size_t slash = name.rfind('/');
                const auto* value = dynamic_cast<const exr::StringAttribute*>(&attribute.attribute());
                if (!value || name.compare(0, prefix.size(), prefix) != 0 || name.substr(slash) != "/name" || value->value() != set) {
                    continue;
                }
                const std::string key = name.substr(0, slash);
                if (const auto* found = header.findTypedAttribute<exr::StringAttribute>(key + "/manifest")) {
                    *manifest = found->value();
                }
                if (const auto* found = header.findTypedAttribute<exr::StringAttribute>(key + "/manif_file")) {
                    *besides = found->value();
                }
                return;
            }
        }
    });
}

bool ExrFile::read(const std::string& path, const ExrInfo& info, const ExrLayer& wanted, float* rgba,
                   std::size_t rowFloats, std::string* error) {
    return guarded(error, [&] {
        exr::MultiPartInputFile file(path.c_str());
        const ExrLayer layer = layerIn(file, wanted);
        if (layer.isDeep) {
            flattenPart(file, layer, info.raster(), rgba, rowFloats);
            return;
        }
        exr::InputPart part(file, layer.part);
        const ExrWindow raster = info.raster();
        const ExrWindow data = windowOf(part.header().dataWindow());
        const int left = data.x - raster.x;
        const int top = data.y - raster.y;
        const bool inside = left >= 0 && top >= 0 && left + data.width <= raster.width && top + data.height <= raster.height;
        if (!inside) {
            // More pixels than the picture has room for (a sequence whose data
            // window grows): the part of them that lies in it.
            const auto rowOf = static_cast<std::size_t>(data.width) * 4;
            std::vector<float> all(rowOf * static_cast<std::size_t>(data.height));
            readPart(part, layer, data, data, all.data(), rowOf);
            const int from = std::max(0, left);
            const int to = std::min(raster.width, left + data.width);
            for (int y = 0; y < raster.height; ++y) {
                float* row = rgba + static_cast<std::size_t>(y) * rowFloats;
                std::fill(row, row + static_cast<std::size_t>(raster.width) * 4, 0.0F);
                if (y >= top && y < top + data.height && to > from) {
                    const float* source = all.data() + static_cast<std::size_t>(y - top) * rowOf + static_cast<std::ptrdiff_t>(from - left) * 4;
                    std::copy(source, source + static_cast<std::ptrdiff_t>(to - from) * 4, row + static_cast<std::ptrdiff_t>(from) * 4);
                }
            }
            return;
        }
        readPart(part, layer, data, raster, rgba, rowFloats);
    });
}

bool ExrFile::readDeep(const std::string& path, const ExrInfo& info, DeepImage* image, std::string* error) {
    return guarded(error, [&] {
        exr::MultiPartInputFile file(path.c_str());
        readDeepPart(file, info.raster(), image);
    });
}

bool ExrFile::writeDeep(const std::string& path, const DeepImage& image, const ExrWriteOptions& options, std::string* error) {
    return guarded(error, [&] {
        if (!image.isValid() || image.width != options.data.width || image.height != options.data.height) {
            throw std::runtime_error("There is no deep picture to write.");
        }
        exr::Header header = headerOf(options);
        header.setType(exr::DEEPSCANLINE);
        // Deep data knows only lossless compression of single rows.
        header.compression() = options.compression == ExrCompression::None ? exr::NO_COMPRESSION : exr::ZIPS_COMPRESSION;
        for (const DeepChannel& channel : DeepChannels) {
            header.channels().insert(channel.name, exr::Channel(channel.type));
        }
        const bool hasNumbers = !image.numbers.empty();
        std::array<std::string, FlatNumbers> numbered;
        for (const NumbersLayer& layer : NumbersLayers) {
            for (int axis = 0; hasNumbers && axis < layer.count; ++axis) {
                numbered[static_cast<std::size_t>(layer.first + axis)] = std::string(layer.name) + "." + Axes[axis];
                header.channels().insert(numbered[static_cast<std::size_t>(layer.first + axis)], exr::Channel(exr::FLOAT));
            }
        }
        std::vector<char*> numbersAt(hasNumbers ? static_cast<std::size_t>(options.data.width) * DeepRows * FlatNumbers : 0);
        std::vector<float> flat; // the numbers of the rows that are written
        exr::DeepScanLineOutputFile file(path.c_str(), header);
        const ExrWindow& data = options.data;
        const auto width = static_cast<std::size_t>(data.width);
        std::vector<unsigned int> counts(width * DeepRows);
        std::vector<char*> addresses(width * DeepRows * std::size(DeepChannels));
        for (int row = 0; row < data.height; row += DeepRows) {
            const int rows = std::min(DeepRows, data.height - row);
            for (std::size_t at = 0; at < static_cast<std::size_t>(rows) * width; ++at) {
                const std::size_t pixel = static_cast<std::size_t>(row) * width + at;
                counts[at] = image.offsets[pixel + 1] - image.offsets[pixel];
                char* const sample = const_cast<char*>(reinterpret_cast<const char*>(image.samples.data() + image.offsets[pixel]));
                for (std::size_t c = 0; c < std::size(DeepChannels); ++c) {
                    addresses[c * DeepRows * width + at] = sample + DeepChannels[c].offset;
                }
            }
            if (hasNumbers) {
                const std::uint32_t begin = image.offsets[static_cast<std::size_t>(row) * width];
                flat.resize(static_cast<std::size_t>(image.offsets[static_cast<std::size_t>(row + rows) * width] - begin) * FlatNumbers);
                for (std::size_t i = 0; i < flat.size() / FlatNumbers; ++i) {
                    unpack(image.numbers[begin + i], flat.data() + i * FlatNumbers);
                }
                for (std::size_t at = 0; at < static_cast<std::size_t>(rows) * width; ++at) {
                    const std::size_t before = image.offsets[static_cast<std::size_t>(row) * width + at] - begin;
                    for (std::size_t c = 0; c < FlatNumbers; ++c) {
                        numbersAt[c * DeepRows * width + at] = reinterpret_cast<char*>(flat.data() + before * FlatNumbers + c);
                    }
                }
            }
            exr::DeepFrameBuffer buffer;
            buffer.insertSampleCountSlice(exr::Slice(exr::UINT, originOf(counts.data(), data.x, data.y + row, data.width),
                                                     sizeof(unsigned int), sizeof(unsigned int) * width));
            for (std::size_t c = 0; c < std::size(DeepChannels); ++c) {
                buffer.insert(DeepChannels[c].name,
                              exr::DeepSlice(DeepChannels[c].type,
                                             originOf(addresses.data() + c * DeepRows * width, data.x, data.y + row, data.width),
                                             sizeof(char*), sizeof(char*) * width, sizeof(DeepSample)));
            }
            for (std::size_t c = 0; hasNumbers && c < FlatNumbers; ++c) {
                buffer.insert(numbered[c], exr::DeepSlice(exr::FLOAT, originOf(numbersAt.data() + c * DeepRows * width, data.x, data.y + row, data.width),
                                                          sizeof(char*), sizeof(char*) * width, FlatNumbers * sizeof(float)));
            }
            file.setFrameBuffer(buffer);
            file.writePixels(rows);
        }
    });
}

class ExrWriter::Impl final {
public:
    void open(const std::string& path, const std::vector<ExrPart>& parts, const ExrWriteOptions& options) {
        close();
        data_ = options.data;
        if (data_.width <= 0 || data_.height <= 0 || parts.empty()) {
            throw std::runtime_error("There is no picture to write.");
        }
        static constexpr exr::Compression Compressions[] = {exr::NO_COMPRESSION, exr::ZIP_COMPRESSION,
                                                            exr::PIZ_COMPRESSION, exr::DWAA_COMPRESSION};
        std::vector<exr::Header> headers;
        for (const ExrPart& part : parts) {
            exr::Header header = headerOf(options);
            header.compression() = Compressions[static_cast<std::size_t>(part.compression.value_or(options.compression))];
            if (parts.size() > 1) {
                header.setName(part.name);
                header.setType(exr::SCANLINEIMAGE);
            }
            for (const ExrPlane& plane : part.planes) {
                header.channels().insert(plane.channel, exr::Channel(plane.half ? exr::HALF : exr::FLOAT));
            }
            headers.push_back(std::move(header));
        }
        parts_ = parts.size();
        next_ = 0;
        if (parts_ == 1) {
            single_ = std::make_unique<exr::OutputFile>(path.c_str(), headers.front());
        } else {
            multi_ = std::make_unique<exr::MultiPartOutputFile>(path.c_str(), headers.data(), static_cast<int>(headers.size()));
        }
    }

    void write(const ExrPart& part) {
        if (next_ >= parts_) {
            throw std::runtime_error("The file has no more parts.");
        }
        const exr::FrameBuffer buffer = bufferOf(part);
        if (single_) {
            single_->setFrameBuffer(buffer);
            single_->writePixels(data_.height);
        } else {
            exr::OutputPart output(*multi_, static_cast<int>(next_));
            output.setFrameBuffer(buffer);
            output.writePixels(data_.height);
        }
        if (++next_ == parts_) {
            close();
        }
    }

    void close() {
        single_.reset();
        multi_.reset();
        parts_ = next_ = 0;
    }

private:
    // OpenEXR 4 writes only slices of the channel's own type: half channels
    // are converted, float planes are read where they are.
    exr::FrameBuffer bufferOf(const ExrPart& part) {
        exr::FrameBuffer buffer;
        const auto insert = [&](const std::string& channel, exr::PixelType type, const void* pixels, std::size_t pixelBytes, std::size_t rowBytes) {
            char* first = const_cast<char*>(static_cast<const char*>(pixels));
            buffer.insert(channel, exr::Slice(type, first - static_cast<std::ptrdiff_t>(data_.x) * static_cast<std::ptrdiff_t>(pixelBytes) -
                                                        static_cast<std::ptrdiff_t>(data_.y) * static_cast<std::ptrdiff_t>(rowBytes),
                                              pixelBytes, rowBytes));
        };
        const auto width = static_cast<std::size_t>(data_.width);
        const std::size_t pixels = width * static_cast<std::size_t>(data_.height);
        const auto halves = static_cast<std::size_t>(std::count_if(part.planes.begin(), part.planes.end(), [](const ExrPlane& plane) { return plane.half; }));
        if (halves_.size() < halves * pixels) {
            halves_.resize(halves * pixels);
        }
        half* target = halves_.data();
        for (const ExrPlane& plane : part.planes) {
            if (!plane.half) {
                insert(plane.channel, exr::FLOAT, plane.pixels, plane.pixelStride * sizeof(float), plane.rowStride * sizeof(float));
                continue;
            }
            parallelFor(data_.height, [&](int begin, int end) {
                for (auto y = static_cast<std::size_t>(begin); y < static_cast<std::size_t>(end); ++y) {
                    const float* source = plane.pixels + y * plane.rowStride;
                    for (std::size_t x = 0; x < width; ++x) {
                        target[y * width + x] = half(source[x * plane.pixelStride]);
                    }
                }
            });
            insert(plane.channel, exr::HALF, target, sizeof(half), sizeof(half) * width);
            target += pixels;
        }
        return buffer;
    }

    ExrWindow data_;
    std::unique_ptr<exr::OutputFile> single_; // one of the two
    std::unique_ptr<exr::MultiPartOutputFile> multi_;
    std::size_t parts_ = 0;
    std::size_t next_ = 0;
    std::vector<half> halves_;
};

bool ExrWriter::open(const std::string& path, const std::vector<ExrPart>& parts, const ExrWriteOptions& options, std::string* error) {
    return guarded(error, [&] { impl_->open(path, parts, options); });
}

bool ExrWriter::write(const ExrPart& part, std::string* error) {
    return guarded(error, [&] { impl_->write(part); });
}

void ExrWriter::close() noexcept {
    guarded(nullptr, [&] { impl_->close(); });
}

#else

namespace {

bool notBuiltIn(std::string* error) {
    if (error) *error = "EXR support is not built in.";
    return false;
}

} // namespace

bool ExrFile::available() noexcept { return false; }
bool ExrFile::info(const std::string&, ExrInfo*, std::string* error) { return notBuiltIn(error); }
bool ExrFile::read(const std::string&, const ExrInfo&, const ExrLayer&, float*, std::size_t, std::string* error) {
    return notBuiltIn(error);
}
bool ExrFile::readDeep(const std::string&, const ExrInfo&, DeepImage*, std::string* error) { return notBuiltIn(error); }
bool ExrFile::writeDeep(const std::string&, const DeepImage&, const ExrWriteOptions&, std::string* error) { return notBuiltIn(error); }
class ExrWriter::Impl final {};

bool ExrWriter::open(const std::string&, const std::vector<ExrPart>&, const ExrWriteOptions&, std::string* error) { return notBuiltIn(error); }
bool ExrWriter::write(const ExrPart&, std::string* error) { return notBuiltIn(error); }
void ExrWriter::close() noexcept {}

#endif

ExrWriter::ExrWriter() : impl_(std::make_unique<Impl>()) {}
ExrWriter::~ExrWriter() = default;

bool ExrFile::write(const std::string& path, const std::vector<ExrPart>& parts, const ExrWriteOptions& options,
                    std::string* error) {
    ExrWriter file;
    return file.open(path, parts, options, error) &&
           std::all_of(parts.begin(), parts.end(), [&](const ExrPart& part) { return file.write(part, error); });
}

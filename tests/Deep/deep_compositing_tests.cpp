// Deep pictures: files, every step on the GPU against the CPU reference and against
// a march through the volumes in thin slices, deep graphs from the nodes to the
// picture, the samples of a 3D render, the time at UHD.

#include "Support/GraphBuild.h"
#include "Support/SceneStage.h"

#include "backend/Deep/DeepImage.h"
#include "backend/Deep/DeepRecipe.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/ImageIO/ExrFile.h"
#include "backend/RenderCore/Scene3D/HalfFloat.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Scene3D/Graph/SceneParameters.h"

#include <OpenEXR/ImfChannelList.h>
#include <OpenEXR/ImfDeepFrameBuffer.h>
#include <OpenEXR/ImfDeepTiledOutputFile.h>
#include <OpenEXR/ImfHeader.h>
#include <OpenEXR/ImfPartType.h>

#include <QElapsedTimer>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>
#include <qfloat16.h>

#include <cmath>
#include <cstring>
#include <limits>
#include <random>

using namespace fxtest;

namespace {

using Color = std::array<float, 4>; // premultiplied
constexpr unsigned AllLayers = 0x3F;

std::uint16_t halfOf(float value) {
    const qfloat16 half(value);
    std::uint16_t bits = 0;
    std::memcpy(&bits, &half, sizeof(bits));
    return bits;
}

DeepSample sampleOf(const Color& color, float front, float back) {
    DeepSample sample;
    for (std::size_t c = 0; c < 4; ++c) {
        sample.rgba[c] = halfOf(color[c]);
    }
    sample.front = front;
    sample.back = back;
    return sample;
}
DeepSample surface(float r, float g, float b, float alpha, float z) { return sampleOf({r * alpha, g * alpha, b * alpha, alpha}, z, z); }
DeepSample volume(float r, float g, float b, float alpha, float front, float back) {
    return sampleOf({r * alpha, g * alpha, b * alpha, alpha}, front, back);
}

DeepImage imageOf(int width, int height, const std::function<std::vector<DeepSample>(int, int)>& pixel) {
    DeepImage image;
    image.width = width;
    image.height = height;
    image.offsets.push_back(0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            const std::vector<DeepSample> samples = pixel(x, y);
            image.samples.insert(image.samples.end(), samples.begin(), samples.end());
            image.offsets.push_back(static_cast<std::uint32_t>(image.samples.size()));
        }
    }
    image.sort();
    return image;
}
DeepImage uniform(const std::vector<DeepSample>& samples) {
    return imageOf(9, 5, [&](int, int) { return samples; });
}

// 0 .. `most` samples in a pixel, surfaces and volumes that overlap.
DeepImage randomImage(int width, int height, int most, unsigned seed) {
    std::mt19937 random(seed);
    std::uniform_real_distribution<float> share(0.0F, 1.0F);
    return imageOf(width, height, [&](int, int) {
        std::vector<DeepSample> samples(static_cast<std::size_t>(share(random) * share(random) * static_cast<float>(most + 1)));
        for (DeepSample& sample : samples) {
            const float front = 1.0F + 20.0F * share(random);
            const float alpha = share(random) < 0.05F ? 1.0F : 0.9F * share(random);
            sample = volume(2.0F * share(random), share(random), share(random), alpha, front,
                            share(random) < 0.5F ? front : front + 4.0F * share(random));
        }
        return samples;
    });
}

struct Flat {
    std::vector<float> color; // premultiplied
    std::vector<float> distance;
};
Flat flattened(const DeepImage& image) {
    Flat flat{std::vector<float>(image.pixels() * 4), std::vector<float>(image.pixels())};
    for (std::size_t pixel = 0; pixel < image.pixels(); ++pixel) {
        image.flatten(pixel, flat.color.data() + 4 * pixel, &flat.distance[pixel]);
    }
    return flat;
}

float worst(const std::vector<float>& a, const std::vector<float>& b) {
    float most = a.size() == b.size() ? 0.0F : std::numeric_limits<float>::infinity();
    for (std::size_t i = 0; i < std::min(a.size(), b.size()); ++i) {
        const float off = std::abs(a[i] - b[i]) / std::max(1.0F, std::abs(b[i]));
        most = std::isnan(off) ? std::numeric_limits<float>::infinity() : std::max(most, off);
    }
    return most;
}

bool same(const DeepImage& a, const DeepImage& b) {
    return a.width == b.width && a.height == b.height && a.offsets == b.offsets && a.samples.size() == b.samples.size() &&
           std::equal(a.samples.begin(), a.samples.end(), b.samples.begin(), [](const DeepSample& x, const DeepSample& y) {
               return std::equal(std::begin(x.rgba), std::end(x.rgba), std::begin(y.rgba)) && x.front == y.front && x.back == y.back;
           });
}

// --- the bench --------------------------------------------------------------------

// Runs a recipe whose Scene and File nodes are given by row.
class Bench final {
public:
    explicit Bench(const std::shared_ptr<VulkanContext>& context) : stage(context) {}

    std::int32_t file(DeepImage image) {
        DeepRecipeNode node;
        node.op = DeepOp::File;
        files_[recipe.nodes.size()] = std::make_shared<const DeepImage>(std::move(image));
        return add(node);
    }
    std::int32_t step(DeepOp op, std::int32_t a, std::int32_t b = -1, const std::vector<float>& values = {}, std::int32_t source = -1) {
        DeepRecipeNode node;
        node.op = op;
        node.inputs = {a, b};
        node.sources[0] = source;
        std::copy(values.begin(), values.end(), node.values.begin());
        return add(node);
    }
    std::int32_t add(const DeepRecipeNode& node) {
        recipe.nodes.push_back(node);
        return static_cast<std::int32_t>(recipe.nodes.size() - 1);
    }

    // The samples and, from the GPU as well, what a camera sees of them.
    struct Result {
        DeepImage samples;
        Flat flat;
        QImage normal;
        QImage position;
        QImage velocity;
    };
    Result run(const SceneRenderJob* scene = nullptr, std::shared_ptr<const ColorLut3D> conversion = {}) {
        recipe.pictures.resize(stage.rows.size());
        recipe.finalize();
        SceneDeepJob job{recipe};
        job.sources.resize(recipe.nodes.size());
        job.conversions.resize(recipe.nodes.size());
        for (std::size_t node = 0; node < recipe.nodes.size(); ++node) {
            job.sources[node].file = files_.count(node) != 0 ? files_[node] : nullptr;
            job.sources[node].scene = recipe.nodes[node].op == DeepOp::Scene ? scene : nullptr;
            job.conversions[node] = recipe.nodes[node].op == DeepOp::Grade ? conversion : nullptr;
        }
        for (const ScenePicture& picture : stage.rows) {
            job.pictures.push_back(picture.image);
        }
        job.layers = AllLayers;
        job.samples = job.numbers = true;
        SceneDeepResult made;
        QString error;
        require(stage.renderer->composeDeep(job, &made, &error), error);
        Result result;
        result.samples = std::move(made.samples);
        const auto layer = [&](SceneLayer wanted) { return made.layers[static_cast<std::size_t>(wanted)]->readback(&error); };
        const QImage picture = layer(SceneLayer::Picture);
        const QImage distance = layer(SceneLayer::Depth);
        result.normal = layer(SceneLayer::Normal);
        result.position = layer(SceneLayer::Position);
        result.velocity = layer(SceneLayer::Velocity);
        require(!picture.isNull() && !distance.isNull(), error);
        for (int y = 0; y < picture.height(); ++y) {
            for (int x = 0; x < picture.width(); ++x) {
                const Pixel p = pixelAt(picture, x, y);
                result.flat.color.insert(result.flat.color.end(), {p[0] * p[3], p[1] * p[3], p[2] * p[3], p[3]});
                result.flat.distance.push_back(pixelAt(distance, x, y)[0]);
            }
        }
        recipe = {};
        files_.clear();
        return result;
    }

    Stage stage;
    DeepRecipe recipe;

private:
    std::map<std::size_t, std::shared_ptr<const DeepImage>> files_;
};

// Straight colour of the first pixel's sample `index`.
Color straight(const DeepImage& image, std::size_t index) {
    require(index < image.samples.size(), "a sample");
    Color color{};
    for (std::size_t c = 0; c < 4; ++c) {
        color[c] = halfToFloat(image.samples[index].rgba[c]);
    }
    for (std::size_t c = 0; c < 3 && color[3] > 0.0F; ++c) {
        color[c] /= color[3];
    }
    return color;
}
bool near(const Color& a, const Color& b, float tolerance) {
    return std::equal(a.begin(), a.end(), b.begin(), [tolerance](float x, float y) { return std::abs(x - y) <= tolerance; });
}
QString text(const Color& c) { return QStringLiteral("(%1, %2, %3, %4)").arg(c[0]).arg(c[1]).arg(c[2]).arg(c[3]); }

// The first pixel of `a`, held out by that of `b` (may be null), marched through in
// thin slices: independent of every formula in the shader.
Color marched(const DeepImage& a, const DeepImage* b, bool bothSeen) {
    constexpr double Step = 1.0 / 2048.0;
    double through = 1.0;
    std::array<double, 4> sum{};
    const auto pass = [&](const DeepImage& image, double at, bool seen, bool surfaces) {
        for (std::uint32_t i = image.offsets[0]; i < image.offsets[1]; ++i) {
            const DeepSample& s = image.samples[i];
            const Color color = straight(image, i);
            const bool isSurface = s.back <= s.front || color[3] >= 0.9999F;
            double alpha = 0.0;
            if (isSurface && surfaces) {
                alpha = s.front >= at && s.front < at + Step ? static_cast<double>(color[3]) : 0.0;
            } else if (!isSurface && !surfaces) {
                const double inside = std::min(at + Step, static_cast<double>(s.back)) - std::max(at, static_cast<double>(s.front));
                alpha = inside > 0.0 ? 1.0 - std::pow(1.0 - static_cast<double>(color[3]), inside / static_cast<double>(s.back - s.front)) : 0.0;
            }
            for (std::size_t c = 0; c < 4 && seen; ++c) {
                sum[c] += through * alpha * (c < 3 ? static_cast<double>(color[c]) : 1.0);
            }
            through *= 1.0 - alpha;
        }
    };
    for (double at = 0.0; at < 20.0; at += Step) {
        for (const bool surfaces : {true, false}) {
            pass(a, at, true, surfaces);
            if (b) {
                pass(*b, at, bothSeen, surfaces);
            }
        }
    }
    return {static_cast<float>(sum[0]), static_cast<float>(sum[1]), static_cast<float>(sum[2]), static_cast<float>(sum[3])};
}
Color firstOf(const Flat& flat) { return {flat.color[0], flat.color[1], flat.color[2], flat.color[3]}; }

// --- files ------------------------------------------------------------------------

// As other renderers write them: in tiles, the numbers by the names Arnold gives them.
void writeTiles(const std::string& path, const DeepImage& image, int tile) {
    namespace exr = OPENEXR_IMF_NAMESPACE;
    exr::Header header(image.width, image.height);
    header.setType(exr::DEEPTILE);
    header.setTileDescription(exr::TileDescription(static_cast<unsigned>(tile), static_cast<unsigned>(tile), exr::ONE_LEVEL));
    header.compression() = exr::ZIPS_COMPRESSION;
    const std::size_t width = static_cast<std::size_t>(image.width);
    std::vector<unsigned int> counts(image.pixels());
    for (std::size_t i = 0; i < counts.size(); ++i) {
        counts[i] = image.offsets[i + 1] - image.offsets[i];
    }
    exr::DeepFrameBuffer buffer;
    buffer.insertSampleCountSlice(exr::Slice(exr::UINT, reinterpret_cast<char*>(counts.data()), sizeof(unsigned), sizeof(unsigned) * width));
    std::vector<std::vector<char*>> addresses;
    addresses.reserve(16);
    const auto slice = [&](const char* name, exr::PixelType type, const void* first, std::size_t stride) {
        header.channels().insert(name, exr::Channel(type));
        std::vector<char*>& at = addresses.emplace_back(image.pixels());
        for (std::size_t i = 0; i < at.size(); ++i) {
            at[i] = const_cast<char*>(static_cast<const char*>(first)) + image.offsets[i] * stride;
        }
        buffer.insert(name, exr::DeepSlice(type, reinterpret_cast<char*>(at.data()), sizeof(char*), sizeof(char*) * width, stride));
    };
    const char* const colours[] = {"R", "G", "B", "A"};
    for (int c = 0; c < 4; ++c) {
        slice(colours[c], exr::HALF, &image.samples[0].rgba[c], sizeof(DeepSample));
    }
    slice("Z", exr::FLOAT, &image.samples[0].front, sizeof(DeepSample));
    slice("ZBack", exr::FLOAT, &image.samples[0].back, sizeof(DeepSample));
    std::vector<Vec3> normals(image.samples.size());
    for (std::size_t i = 0; i < image.numbers.size(); ++i) {
        normals[i] = image.numbers[i].normalAt().value_or(Vec3{0, 0, 0});
    }
    if (!image.numbers.empty()) {
        slice("N.X", exr::FLOAT, &normals[0].x, sizeof(Vec3));
        slice("N.Y", exr::FLOAT, &normals[0].y, sizeof(Vec3));
        slice("N.Z", exr::FLOAT, &normals[0].z, sizeof(Vec3));
    }
    exr::DeepTiledOutputFile file(path.c_str(), header);
    file.setFrameBuffer(buffer);
    file.writeTiles(0, file.numXTiles() - 1, 0, file.numYTiles() - 1);
}

// What samples know besides, to files and back.
void testNumbers() {
    // Halves are rounded as the hardware does it.
    std::mt19937 random(4);
    bool rounded = true;
    for (int i = 0; i < 2000000 && rounded; ++i) {
        const std::uint32_t bits = static_cast<std::uint32_t>(random());
        float value = 0.0F;
        std::memcpy(&value, &bits, sizeof value);
        rounded = std::isnan(value) || floatToHalf(value) == halfOf(value);
        const float usual = std::ldexp(static_cast<float>(static_cast<std::int32_t>(bits)) * 0x1p-31F, static_cast<int>(bits % 48) - 28);
        rounded = rounded && floatToHalf(usual) == halfOf(usual);
    }
    check(rounded, "every float becomes the nearest half");
    std::uniform_real_distribution<float> share(-1.0F, 1.0F);
    float off = 0.0F;
    for (int i = 0; i < 100000; ++i) {
        const Vec3 way = normalized(Vec3{share(random), share(random), share(random)});
        DeepNumbers one;
        one.setNormal(way * 3.0F);
        off = std::max(off, length(*one.normalAt() - way));
    }
    check(off < 1e-4F, QStringLiteral("a normal in 32 bit is off by %1").arg(off));
    DeepNumbers none;
    none.setNormal({0, 0, 0});
    none.setVelocity(std::numeric_limits<float>::quiet_NaN(), 0);
    none.setPosition({0, std::numeric_limits<float>::infinity(), 0});
    check(none == DeepNumbers{} && !none.normalAt() && !none.velocityAt() && !none.positionAt(), "what is no number is not known");

    DeepImage image = randomImage(83, 61, 9, 11);
    for (std::size_t i = 0; i < image.samples.size(); ++i) {
        DeepNumbers& numbers = image.numbers.emplace_back();
        numbers.setNormal({share(random), share(random), share(random)});
        numbers.setVelocity(9.0F * share(random), 9.0F * share(random));
        numbers.setPosition({share(random), share(random), 50.0F * share(random)});
    }
    QTemporaryDir directory;
    const std::string path = directory.filePath(QStringLiteral("numbers.exr")).toStdString();
    ExrWriteOptions options;
    options.data = {0, 0, image.width, image.height};
    std::string error;
    ExrInfo info;
    const auto back = [&] {
        DeepImage read;
        require(ExrFile::info(path, &info, &error) && ExrFile::readDeep(path, info, &read, &error), QString::fromStdString(error));
        return read;
    };
    const auto turned = [&](const DeepImage& read) {
        float most = read.numbers.size() == image.numbers.size() ? 0.0F : 1.0F;
        for (std::size_t i = 0; most < 1.0F && i < read.numbers.size(); ++i) {
            most = std::max(most, length(read.numbers[i].normalAt().value_or(Vec3{9, 9, 9}) - *image.numbers[i].normalAt()));
        }
        return most;
    };
    require(ExrFile::writeDeep(path, image, options, &error), QString::fromStdString(error));
    const DeepImage read = back();
    bool kept = same(read, image) && read.numbers.size() == image.numbers.size();
    for (std::size_t i = 0; kept && i < read.numbers.size(); ++i) {
        kept = read.numbers[i].velocity == image.numbers[i].velocity && read.numbers[i].position == image.numbers[i].position;
    }
    check(kept && turned(read) < 1e-4F, "motion and position come back bit for bit, normals nearly");
    std::vector<float> pixels(image.pixels() * 4);
    for (const char* layer : {"normal", "velocity", "position"}) {
        require(ExrFile::read(path, layer, pixels.data(), static_cast<std::size_t>(image.width) * 4, &error), QString::fromStdString(error));
        bool right = true;
        for (std::size_t pixel = 0; pixel < image.pixels() && right; ++pixel) {
            std::uint32_t first = image.offsets[pixel];
            while (first < image.offsets[pixel + 1] && image.samples[first].rgba[3] == 0) {
                ++first;
            }
            const bool there = first < image.offsets[pixel + 1];
            const float* seen = pixels.data() + 4 * pixel;
            right = seen[3] == (there ? 1.0F : 0.0F);
            if (right && there) {
                const DeepNumbers& numbers = image.numbers[first];
                const Vec3 wanted = layer[0] == 'n' ? *numbers.normalAt() : layer[0] == 'p' ? *numbers.positionAt()
                                    : Vec3{(*numbers.velocityAt())[0], (*numbers.velocityAt())[1], 0};
                right = length(Vec3{seen[0], seen[1], seen[2]} - wanted) < 2e-4F;
            }
        }
        check(right, QStringLiteral("layer %1 of the file is that of the nearest sample").arg(QLatin1String(layer)));
    }
    for (const int tile : {16, 64, 100}) { // smaller and larger than what is read at a time, than the picture
        writeTiles(path, image, tile);
        const DeepImage tiled = back();
        check(info.hasDeep() && same(tiled, image) && turned(tiled) < 1e-4F, QStringLiteral("tiles of %1").arg(tile));
    }
    require(ExrFile::read(path, "", pixels.data(), static_cast<std::size_t>(image.width) * 4, &error), QString::fromStdString(error));
    check(worst(pixels, flattened(image).color) < 1e-5F, "tiles as a picture");
    QFile file(QString::fromStdString(path));
    require(file.open(QIODevice::ReadWrite) && file.resize(file.size() / 2), "half a file");
    file.close();
    DeepImage broken;
    check(!ExrFile::readDeep(path, info, &broken, &error) && !error.empty(), "half a file of tiles is an error");
}

void testFiles() {
    QTemporaryDir directory;
    const std::string path = directory.filePath(QStringLiteral("deep.exr")).toStdString();
    const auto optionsOf = [](const DeepImage& image) {
        ExrWriteOptions options;
        options.data = {0, 0, image.width, image.height};
        return options;
    };
    std::string error;
    const auto back = [&](const DeepImage& image) {
        require(ExrFile::writeDeep(path, image, optionsOf(image), &error), QString::fromStdString(error));
        ExrInfo info;
        require(ExrFile::info(path, &info, &error), QString::fromStdString(error));
        check(info.hasDeep(), "the file says that it is deep");
        DeepImage read;
        require(ExrFile::readDeep(path, info, &read, &error), QString::fromStdString(error));
        return read;
    };
    const DeepImage image = randomImage(83, 61, 40, 1);
    check(same(back(image), image), "up to 40 samples a pixel come back bit for bit");
    // The same file as an ordinary picture.
    std::vector<float> pixels(image.pixels() * 4);
    require(ExrFile::read(path, "", pixels.data(), static_cast<std::size_t>(image.width) * 4, &error), QString::fromStdString(error));
    check(worst(pixels, flattened(image).color) < 1e-5F, "read as a picture it is what a camera sees");
    const DeepImage none = imageOf(7, 3, [](int, int) { return std::vector<DeepSample>(); });
    check(same(back(none), none), "a file without any sample");
    const DeepImage lonely = imageOf(1, 1, [](int, int) { return std::vector<DeepSample>(3000, surface(1, 1, 1, 0.001F, 2.0F)); });
    check(same(back(lonely), lonely), "3000 samples in one pixel");

    // Out of order, as some programs write them.
    DeepImage wild = imageOf(4, 4, [](int, int) { return std::vector<DeepSample>{surface(1, 0, 0, 0.5F, 2), surface(0, 1, 0, 0.5F, 3)}; });
    const DeepImage sorted = wild;
    std::swap(wild.samples[0], wild.samples[1]);
    check(same(back(wild), sorted), "samples out of order are put in order");
    wild.samples[0].front = std::numeric_limits<float>::quiet_NaN();
    wild.samples[2].rgba[0] = 0x7C00; // infinity
    const Flat safe = flattened(back(wild));
    check(std::all_of(safe.color.begin(), safe.color.end(), [](float v) { return std::isfinite(v); }), "numbers that are none do no harm");

    // Broken files and pictures.
    require(ExrFile::writeDeep(path, image, optionsOf(image), &error), QString::fromStdString(error));
    ExrInfo info;
    require(ExrFile::info(path, &info, &error), QString::fromStdString(error));
    QFile file(QString::fromStdString(path));
    require(file.open(QIODevice::ReadWrite) && file.resize(file.size() / 2), "half a file");
    file.close();
    DeepImage broken;
    error.clear();
    const bool read = ExrFile::readDeep(path, info, &broken, &error);
    check(!read ? !error.empty() : broken.isValid(), "half a file: an error, or a picture that holds together");
    DeepImage wrong = image;
    wrong.offsets[5] = 1U << 30;
    check(!wrong.isValid() && !ExrFile::writeDeep(path, wrong, optionsOf(image), &error), "offsets out of range are refused");
}

// --- steps ------------------------------------------------------------------------

void testFlatten(Bench& bench) {
    for (const int most : {3, 40, 400}) {
        const DeepImage image = randomImage(most > 100 ? 40 : 333, most > 100 ? 23 : 77, most, static_cast<unsigned>(most));
        bench.file(image);
        const Bench::Result result = bench.run();
        const Flat expected = flattened(image);
        const float off = worst(result.flat.color, expected.color);
        check(same(result.samples, image), QStringLiteral("%1 samples through the GPU unchanged").arg(most));
        check(off < 2e-4F && worst(result.flat.distance, expected.distance) < 1e-6F,
              QStringLiteral("flat, up to %1 samples: GPU and CPU %2 apart").arg(most).arg(off));
    }
    bench.file(imageOf(16, 16, [](int, int) { return std::vector<DeepSample>(); }));
    const Bench::Result empty = bench.run();
    check(empty.samples.samples.empty() && *std::max_element(empty.flat.color.begin(), empty.flat.color.end()) == 0.0F, "nothing stays nothing");
    // More pixels than two levels of the prefix sum hold.
    const DeepImage large = randomImage(700, 401, 2, 9);
    bench.file(large);
    check(same(bench.run().samples, large), "280 700 pixels: three levels of sums");
}

void testMerge(Bench& bench) {
    const DeepImage a = randomImage(101, 67, 12, 21);
    const DeepImage b = randomImage(101, 67, 12, 22);
    bench.step(DeepOp::Merge, bench.file(a), bench.file(b));
    const Bench::Result result = bench.run();
    const DeepImage both = imageOf(a.width, a.height, [&](int x, int y) {
        const std::size_t pixel = static_cast<std::size_t>(y * a.width + x);
        std::vector<DeepSample> samples(a.samples.begin() + a.offsets[pixel], a.samples.begin() + a.offsets[pixel + 1]);
        samples.insert(samples.end(), b.samples.begin() + b.offsets[pixel], b.samples.begin() + b.offsets[pixel + 1]);
        return samples;
    });
    check(same(result.samples, both), "merged: every sample of both, by distance");
    check(worst(result.flat.color, flattened(both).color) < 2e-4F, "and the picture of them");

    // Fogs that overlap in part, a pane inside, one fog within another.
    const std::pair<std::vector<DeepSample>, std::vector<DeepSample>> cases[] = {
        {{volume(1, 0, 0, 0.5F, 2, 6)}, {volume(0, 1, 0, 0.8F, 4, 8)}},
        {{volume(1, 0, 0, 0.6F, 2, 10)}, {volume(0, 0, 1, 0.7F, 4, 5), surface(0, 1, 0, 0.5F, 7)}},
        {{volume(1, 1, 0, 0.9F, 3, 4)}, {volume(0, 1, 1, 0.9F, 3, 4)}},
        {{surface(1, 0, 0, 1, 5)}, {volume(0, 1, 0, 0.75F, 4, 6)}}};
    for (const auto& [front, back] : cases) {
        const DeepImage first = uniform(front);
        const DeepImage second = uniform(back);
        bench.step(DeepOp::Merge, bench.file(first), bench.file(second));
        const Color merged = firstOf(bench.run().flat);
        const Color expected = marched(first, &second, true);
        check(near(merged, expected, 1e-3F), QStringLiteral("overlap %1, marched %2").arg(text(merged), text(expected)));
        bench.step(DeepOp::Holdout, bench.file(first), bench.file(second));
        const Color held = firstOf(bench.run().flat);
        const Color open = marched(first, &second, false);
        check(near(held, open, 1e-3F), QStringLiteral("held out %1, marched %2").arg(text(held), text(open)));
    }
    // Of different size: B is fitted to A.
    const DeepImage small = imageOf(8, 8, [](int x, int) { return std::vector<DeepSample>{surface(x < 4 ? 1.0F : 0.0F, 0, 1, 1, 1)}; });
    const DeepImage big = imageOf(32, 32, [](int, int) { return std::vector<DeepSample>{surface(0, 1, 0, 1, 2)}; });
    bench.step(DeepOp::Merge, bench.file(big), bench.file(small));
    const Bench::Result fitted = bench.run();
    bool full = fitted.samples.width == 32;
    for (std::size_t i = 0; full && i < fitted.flat.distance.size(); ++i) {
        full = std::abs(fitted.flat.color[4 * i + 3] - 1.0F) < 1e-3F;
    }
    check(full && std::abs(fitted.flat.color[0] - 1.0F) < 1e-3F && fitted.flat.color[4 * 31] == 0.0F && std::abs(fitted.flat.color[4 * 15] - 0.625F) < 2e-3F &&
              std::abs(fitted.flat.color[4 * 16] - 0.375F) < 2e-3F,
          "a picture of another size is fitted: soft between its pixels, whole up to its edges");
    // One node read twice.
    const std::int32_t source = bench.file(a);
    bench.step(DeepOp::Merge, source, bench.step(DeepOp::Crop, source, -1, {0.0F, 8.0F}));
    const Bench::Result shared = bench.run();
    const auto kept = static_cast<std::size_t>(std::count_if(a.samples.begin(), a.samples.end(), [](const DeepSample& sample) { return sample.front <= 8.0F; }));
    check(shared.samples.samples.size() == a.samples.size() + kept, "a step that feeds two others is not changed by either; what is cropped is gone");
}

void testMaps(Bench& bench) {
    // Near and far: volumes are cut with the alpha of what is left.
    const std::vector<DeepSample> fog{volume(0.5F, 1, 2, 0.75F, 2, 4), surface(1, 0, 0, 0.5F, 1), surface(0, 1, 0, 0.5F, 6)};
    bench.step(DeepOp::Crop, bench.file(uniform(fog)), -1, {3.0F, 5.0F});
    const Bench::Result cropped = bench.run();
    check(near(firstOf(cropped.flat), {0.25F, 0.5F, 1.0F, 0.5F}, 1e-3F) && std::abs(cropped.flat.distance[0] - 3.0F) < 1e-6F,
          "half of a fog of 0.75 has the alpha 0.5: " + text(firstOf(cropped.flat)));
    bench.step(DeepOp::Crop, bench.file(uniform(fog)), -1, {0.0F, 100000.0F});
    check(same(bench.run().samples, uniform(fog)), "a crop around everything changes nothing");

    // Moved: right and up, away.
    const DeepImage dots = imageOf(10, 10, [](int x, int y) {
        return x == 3 && y == 7 ? std::vector<DeepSample>{surface(1, 0, 0, 1, 5), volume(0, 1, 0, 0.5F, 6, 7)} : std::vector<DeepSample>();
    });
    bench.step(DeepOp::Place, bench.file(dots), -1, {0.2F, 0.3F, 2.0F, 1.0F, 1.0F});
    const DeepImage moved = bench.run().samples;
    const std::size_t target = 4 * 10 + 5;
    check(moved.samples.size() == 2 && moved.offsets[target] == 0 && moved.offsets[target + 1] == 2, "two pixels right, three up");
    check(moved.samples.size() == 2 && moved.samples[0].front == 11.0F && moved.samples[1].front == 13.0F && moved.samples[1].back == 15.0F,
          "twice as far and a metre more");

    // A grade leaves alpha and distance alone.
    std::vector<float> grade(DeepGradeValues::Count, 0.0F);
    const DeepRecipeNode neutral = DeepRecipeNode::conversion(0, {}, {});
    std::copy(neutral.values.begin(), neutral.values.end(), grade.begin());
    const DeepImage image = randomImage(50, 40, 8, 5);
    bench.step(DeepOp::Grade, bench.file(image), -1, grade);
    const DeepImage unchanged = bench.run().samples;
    bool close = unchanged.offsets == image.offsets;
    for (std::size_t i = 0; close && i < image.samples.size(); ++i) {
        for (int c = 0; c < 4; ++c) {
            const float expected = halfToFloat(image.samples[i].rgba[c]);
            close = close && std::abs(halfToFloat(unchanged.samples[i].rgba[c]) - expected) <= 0.002F * std::max(expected, 0.01F);
        }
    }
    check(close, "a neutral grade changes nothing");
    grade[DeepGradeValues::Gain] = 2.0F;
    grade[DeepGradeValues::Lift + 1] = 0.5F;
    grade[DeepGradeValues::Power + 2] = 0.5F;
    bench.step(DeepOp::Grade, bench.file(uniform({volume(0.25F, 0.5F, 0.25F, 0.5F, 2, 3)})), -1, grade);
    const DeepImage graded = bench.run().samples;
    check(near(straight(graded, 0), {0.5F, 0.75F, 0.5F, 0.5F}, 2e-3F) && graded.samples[0].front == 2.0F && graded.samples[0].back == 3.0F,
          "gain, lift and gamma on the straight colour: " + text(straight(graded, 0)));

    // The colours of a picture.
    const std::int32_t paint = bench.stage.picture(16, 16, [](float, float) { return Pixel{0.2F, 0.4F, 0.6F, 0.36F}; });
    const std::vector<DeepSample> panes{surface(1, 0, 0, 0.5F, 1), volume(0, 1, 0, 0.5F, 2, 3)};
    bench.step(DeepOp::Recolor, bench.file(uniform(panes)), -1, {0.0F}, paint);
    const Bench::Result recolored = bench.run();
    check(near(firstOf(recolored.flat), {0.15F, 0.3F, 0.45F, 0.75F}, 1e-3F), "recoloured, alpha kept: " + text(firstOf(recolored.flat)));
    bench.step(DeepOp::Recolor, bench.file(uniform(panes)), -1, {1.0F}, paint);
    const Bench::Result whole = bench.run();
    check(near(firstOf(whole.flat), {0.072F, 0.144F, 0.216F, 0.36F}, 1e-3F) && near(straight(whole.samples, 0), {0.2F, 0.4F, 0.6F, 0.2F}, 2e-3F),
          "with the alpha of the picture, shared among the samples: " + text(firstOf(whole.flat)));

    // A picture and its distances.
    DeepRecipeNode node;
    node.op = DeepOp::Picture;
    node.sources = {bench.stage.picture(8, 8, [](float u, float) { return Pixel{1, 0.5F, 0.25F, u < 0.5F ? 0.5F : 0.0F}; }),
                    bench.stage.picture(8, 8, [](float, float v) { return v < 0.5F ? Pixel{4, 4, 4, 1} : Pixel{}; }, true)};
    node.values[DeepPictureValues::Offset] = 0.5F;
    node.values[DeepPictureValues::Thickness] = 2.0F;
    bench.add(node);
    const DeepImage made = bench.run().samples;
    const auto at = [&made](std::size_t pixel) { return made.samples[made.offsets[pixel]]; };
    check(made.samples.size() == 32 && at(0).front == 4.5F && at(0).back == 6.5F && at(56).front == DeepFar && at(56).back == DeepFar,
          "a sample where there is something, behind everything without a distance");
}

// --- 3D ---------------------------------------------------------------------------

std::vector<DeepSample> pixelOf(const DeepImage& image, int x, int y) {
    const std::size_t pixel = static_cast<std::size_t>(y * image.width + x);
    return {image.samples.begin() + image.offsets[pixel], image.samples.begin() + image.offsets[pixel + 1]};
}

void testScene(Bench& bench) {
    // Twelve panes, one of them opaque: more than any fixed number of layers.
    Scene3D scene;
    for (int i = 0; i < 12; ++i) {
        SurfaceMaterial material;
        material.shading = SurfaceShading::Unlit;
        material.baseColor = {static_cast<float>(i) / 12.0F, 4.0F, 0.0F};
        material.alpha = i == 10 ? SurfaceAlpha::Opaque : SurfaceAlpha::Blend;
        material.opacity = i == 10 ? 1.0F : 0.25F;
        scene.addMesh("pane" + std::to_string(i), MeshPrimitives::plane(), material,
                      translation({0, 0, 1.0F - 0.25F * static_cast<float>(i)}) * axisRotation(0, 90.0F) * scaling({2, 2, 2}));
    }
    SceneFrameData data;
    buildFrameData(scene, evaluateWorld(scene), dark(), CameraOptics{}, 128, 128, &data);
    SceneRenderJob job{data};
    const auto shoot = [&](const SceneRenderJob& render) {
        DeepRecipeNode node;
        node.op = DeepOp::Scene;
        bench.add(node);
        return bench.run(&render);
    };
    const Bench::Result result = shoot(job);
    const std::vector<DeepSample> middle = pixelOf(result.samples, 70, 60); // not where two triangles meet
    check(middle.size() == 11, QStringLiteral("eleven surfaces up to the opaque one, %1 seen").arg(middle.size()));
    bool right = middle.size() == 11;
    for (std::size_t i = 0; right && i < middle.size(); ++i) {
        const float alpha = i == 10 ? 1.0F : 0.25F;
        right = std::abs(middle[i].front - (4.0F + 0.25F * static_cast<float>(i))) < 1e-4F && std::abs(halfToFloat(middle[i].rgba[3]) - alpha) < 1e-3F &&
                std::abs(halfToFloat(middle[i].rgba[1]) - 4.0F * alpha) < 1e-2F &&
                std::abs(halfToFloat(middle[i].rgba[0]) - alpha * static_cast<float>(i) / 12.0F) < 1e-3F;
    }
    check(right, "their distances, colours and alphas, front to back");
    check(pixelOf(result.samples, 1, 1).empty(), "no surface, no sample");
    SceneLayerImages flat;
    QString error;
    job.precision = Render3DOptions::Precision::Float;
    require(bench.stage.renderer->renderToDevice(job, &flat, &error), error);
    const Pixel rendered = pixelAt(flat[0]->readback(&error), 64, 64);
    const float* seen = result.flat.color.data() + 4 * (64 * 128 + 64);
    check(near({rendered[0] * rendered[3], rendered[1] * rendered[3], rendered[2] * rendered[3], rendered[3]}, {seen[0], seen[1], seen[2], seen[3]}, 6e-3F),
          "flattened it is the picture of the renderer: " + text({seen[0], seen[1], seen[2], seen[3]}));
    // The same picture again takes its memory from the pool.
    const auto created = bench.stage.renderer->statistics().deepBuffers;
    shoot(job);
    check(bench.stage.renderer->statistics().deepBuffers == created, "a second frame allocates nothing");
    Scene3D nothing;
    buildFrameData(nothing, evaluateWorld(nothing), dark(), CameraOptics{}, 64, 64, &data);
    check(shoot(job).samples.samples.empty(), "an empty scene has no samples");
}

// Edges, the numbers of the samples, and moves by less than a pixel, against the
// picture and the layers of the renderer.
void testCoverage(Bench& bench) {
    constexpr int Size = 128;
    // None goes through another: where surfaces cross within a pixel, one hides the other
    // whole, since a sample has one distance.
    Scene3D scene;
    const auto material = [](float r, float g, float b, float opacity) {
        SurfaceMaterial made;
        made.shading = SurfaceShading::Unlit;
        made.baseColor = {r, g, b};
        made.alpha = opacity < 1.0F ? SurfaceAlpha::Blend : SurfaceAlpha::Opaque;
        made.opacity = opacity;
        made.culling = CullingMode::DoubleSided;
        return made;
    };
    scene.addMesh("block", MeshPrimitives::cube(), material(1, 0.5F, 0.1F, 1), axisRotation(2, 17) * axisRotation(1, 31) * scaling({1.3F, 1.3F, 1.3F}));
    scene.addMesh("glass", MeshPrimitives::cube(), material(0.1F, 0.6F, 2, 0.4F), translation({0.3F, 0.2F, 2.1F}) * axisRotation(2, 40) * axisRotation(0, 25));
    scene.addMesh("ball", MeshPrimitives::sphere(48, 24), material(0.3F, 1, 0.3F, 0.7F), translation({-1.1F, 0.3F, 1.7F}));
    CameraOptics optics;
    scene.activeCamera = scene.addCamera("camera", optics, translation({0, 0, 5}));
    Scene3D next = scene;
    next.local[0] = translation({0.05F, 0.02F, 0}) * scene.local[0];
    SceneMoments moments;
    moments.next = &next;
    const Shot shot = bench.stage.shoot(scene, dark(), moments, AllLayers);
    SceneRenderJob job{shot.data};
    const auto deep = [&](int taps) {
        job.deepTaps = taps;
        DeepRecipeNode node;
        node.op = DeepOp::Scene;
        bench.add(node);
        return bench.run(&job);
    };
    const Bench::Result four = deep(4);
    std::vector<float> smooth;
    int edges = 0;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            const Pixel p = shot.at(x, y);
            smooth.insert(smooth.end(), {p[0] * p[3], p[1] * p[3], p[2] * p[3], p[3]});
            edges += p[3] > 0.0F && p[3] < 0.39F ? 1 : 0;
        }
    }
    const float off = worst(four.flat.color, smooth);
    std::printf("edges: %d pixels, worst difference to the smoothed picture %.4f, %.2f samples a pixel\n", edges, off,
                static_cast<double>(four.samples.samples.size()) / (Size * Size));
    check(edges > 20 && off < 6e-3F, QStringLiteral("flattened, every edge is as smooth as in the picture: %1").arg(off));
    // One tap knows no shares; eight know more than four.
    const auto shares = [&](const Bench::Result& result) {
        std::vector<int> found;
        for (std::size_t i = 0; i < result.samples.pixels(); ++i) {
            if (result.samples.offsets[i + 1] - result.samples.offsets[i] == 1) { // the block alone
                const float alpha = halfToFloat(result.samples.samples[result.samples.offsets[i]].rgba[3]);
                const DeepSample& s = result.samples.samples[result.samples.offsets[i]];
                if (halfToFloat(s.rgba[0]) > 5.0F * halfToFloat(s.rgba[2])) {
                    found.push_back(static_cast<int>(std::lround(alpha * 8.0F)));
                }
            }
        }
        std::sort(found.begin(), found.end());
        found.erase(std::unique(found.begin(), found.end()), found.end());
        return found;
    };
    check(shares(deep(1)) == std::vector<int>{8}, "a tap a pixel: all or nothing");
    check(shares(four) == std::vector<int>({2, 4, 6, 8}), "quarters with four taps");
    if (shares(deep(8)).size() < 7) {
        check(shares(deep(8)) == shares(four), "eighths with eight taps, or the GPU has only four");
    }

    // The numbers of the nearest surface, where the layers of the renderer are of it too.
    float worstNormal = 0.0F, worstPosition = 0.0F, worstVelocity = 0.0F;
    int compared = 0;
    for (int y = 0; y < Size; ++y) {
        for (int x = 0; x < Size; ++x) {
            const Pixel depth = shot.at(x, y, SceneLayer::Depth);
            const auto pixel = static_cast<std::size_t>(y * Size + x);
            if (depth[3] == 0.0F || std::abs(four.flat.distance[pixel] - depth[0]) > 1e-4F) {
                continue;
            }
            const float alpha = halfToFloat(pixelOf(four.samples, x, y).front().rgba[3]);
            if (std::min({std::abs(alpha - 1.0F), std::abs(alpha - 0.4F), std::abs(alpha - 0.7F)}) > 1e-3F) {
                continue; // an edge: the layers are of another place in the pixel
            }
            ++compared;
            const auto apart = [&](const QImage& image, SceneLayer layer) {
                const Pixel a = pixelAt(image, x, y);
                const Pixel b = shot.at(x, y, layer);
                return a[3] == 1.0F ? std::max({std::abs(a[0] - b[0]), std::abs(a[1] - b[1]), std::abs(a[2] - b[2])}) : 1.0F;
            };
            worstNormal = std::max(worstNormal, apart(four.normal, SceneLayer::Normal));
            worstPosition = std::max(worstPosition, apart(four.position, SceneLayer::Position));
            worstVelocity = std::max(worstVelocity, apart(four.velocity, SceneLayer::Velocity));
        }
    }
    std::printf("numbers: %d pixels, normal %.5f, position %.5f m, velocity %.5f px off\n", compared, worstNormal, worstPosition, worstVelocity);
    check(compared > 1000 && worstNormal < 2e-3F && worstPosition < 2e-3F && worstVelocity < 2e-2F, "normal, position and motion of the samples are those of the layers");
}

void testShares(Bench& bench) {
    // Moved by less than a pixel: as the flat picture between its pixels.
    DeepImage image = randomImage(24, 20, 5, 21);
    for (DeepSample& sample : image.samples) { // where volumes of several pixels go through each other only the alpha is that of the mean
        sample.back = sample.front;
    }
    const Flat before = flattened(image);
    const auto at = [&](const std::vector<float>& of, int x, int y, std::size_t c) {
        return x < 0 || y < 0 || x >= image.width || y >= image.height ? 0.0F : of[4 * static_cast<std::size_t>(y * image.width + x) + c];
    };
    const auto placed = [&](float right, float up, float size) {
        bench.step(DeepOp::Place, bench.file(image), -1, {right / 24.0F, up / 20.0F, 1.0F, 0.0F, size});
        return bench.run();
    };
    for (const auto& [right, up] : {std::pair{0.5F, 0.0F}, std::pair{2.25F, -1.75F}, std::pair{-0.1F, 0.6F}}) {
        const Bench::Result moved = placed(right, up, 1.0F);
        std::vector<float> wanted;
        for (int y = 0; y < image.height; ++y) {
            for (int x = 0; x < image.width; ++x) {
                const float u = static_cast<float>(x) - right;
                const float v = static_cast<float>(y) + up;
                const int left = static_cast<int>(std::floor(u));
                const int top = static_cast<int>(std::floor(v));
                const float s = u - static_cast<float>(left);
                const float t = v - static_cast<float>(top);
                for (std::size_t c = 0; c < 4; ++c) {
                    wanted.push_back((at(before.color, left, top, c) * (1 - s) + at(before.color, left + 1, top, c) * s) * (1 - t) +
                                     (at(before.color, left, top + 1, c) * (1 - s) + at(before.color, left + 1, top + 1, c) * s) * t);
                }
            }
        }
        const float off = worst(moved.flat.color, wanted);
        check(off < 8e-3F, QStringLiteral("moved by %1, %2 pixels: off by %3").arg(right).arg(up).arg(off));
        bool ordered = moved.samples.isValid();
        for (std::size_t i = 0; ordered && i < moved.samples.pixels(); ++i) {
            ordered = std::is_sorted(moved.samples.samples.begin() + moved.samples.offsets[i], moved.samples.samples.begin() + moved.samples.offsets[i + 1],
                                     [](const DeepSample& a, const DeepSample& b) { return a.front < b.front; });
        }
        check(ordered, "and the samples are in order");
    }
    check(same(placed(3.0F, 0.0F, 1.0F).samples, imageOf(24, 20, [&](int x, int y) { return x < 3 ? std::vector<DeepSample>() : pixelOf(image, x - 3, y); })),
          "whole pixels stay bit for bit");
    // Half as large: four pixels in one, in the middle, nothing around.
    const Bench::Result half = placed(0.0F, 0.0F, 0.5F);
    std::vector<float> wanted;
    for (int y = 0; y < image.height; ++y) {
        for (int x = 0; x < image.width; ++x) {
            for (std::size_t c = 0; c < 4; ++c) {
                const int u = 2 * (x - 6);
                const int v = 2 * (y - 5);
                wanted.push_back((at(before.color, u, v, c) + at(before.color, u + 1, v, c) + at(before.color, u, v + 1, c) + at(before.color, u + 1, v + 1, c)) / 4.0F);
            }
        }
    }
    check(worst(half.flat.color, wanted) < 8e-3F, QStringLiteral("half as large, off by %1").arg(worst(half.flat.color, wanted)));
    // One colour stays one at any size, however far the row of samples goes.
    for (const float size : {0.03F, 0.7F, 1.9F, 40.0F}) {
        bench.step(DeepOp::Place, bench.file(imageOf(40, 40, [](int, int) { return std::vector<DeepSample>{surface(1, 1, 0, 0.5F, 2), surface(0, 1, 1, 1, 3)}; })), -1,
                   {0.0F, 0.0F, 1.0F, 0.0F, size});
        const Bench::Result scaled = bench.run();
        const float* middle = scaled.flat.color.data() + 4 * (20 * 40 + 20);
        const bool small = size < 0.1F; // it covers a pixel in part
        check(small ? middle[3] > 0.1F && middle[3] < 1.0F : near({middle[0], middle[1], middle[2], middle[3]}, {0.5F, 1, 0.5F, 1}, 3e-3F),
              QStringLiteral("scaled by %1: %2").arg(size).arg(text({middle[0], middle[1], middle[2], middle[3]})));
    }
    // Motion grows with the picture.
    DeepImage moving = uniform({surface(1, 1, 1, 1, 2)});
    moving.numbers.resize(moving.samples.size());
    for (DeepNumbers& numbers : moving.numbers) {
        numbers.setVelocity(3, -2);
        numbers.setNormal({0, 1, 0});
    }
    bench.step(DeepOp::Place, bench.file(moving), -1, {0, 0, 1, 0, 2});
    const DeepImage larger = bench.run().samples;
    check(!larger.numbers.empty() && *larger.numbers[0].velocityAt() == std::array<float, 2>{6, -4} && larger.numbers[0].normalAt()->y > 0.999F &&
              !larger.numbers[0].positionAt(),
          "twice as large moves twice as far; what is not known stays so");
    // Merged with a picture that knows nothing.
    bench.step(DeepOp::Merge, bench.file(moving), bench.file(uniform({surface(1, 0, 0, 1, 1)})));
    const Bench::Result mixed = bench.run();
    check(mixed.samples.numbers.size() == mixed.samples.samples.size() && !mixed.samples.numbers[0].normalAt() && mixed.samples.numbers[1].normalAt() &&
              pixelAt(mixed.normal, 0, 0)[1] > 0.999F,
          "each sample keeps its own numbers; the layer shows the nearest that is known");
}

// --- graphs -----------------------------------------------------------------------

// The footage of requests that show nothing but renders.
SceneFootage footageOf(const std::vector<ScenePictureSource>& pictures) {
    SceneFootage footage;
    for (const ScenePictureSource& picture : pictures) {
        std::vector<SceneMedia>& media = footage.pictures.emplace_back();
        for (const EffectMediaRequest& request : picture.chain->media()) {
            media.push_back({nullptr, std::make_shared<const SceneFootage>(footageOf(request.worn()))});
        }
    }
    return footage;
}

class Graph final {
public:
    explicit Graph(const std::shared_ptr<VulkanContext>& context)
        : source(std::make_unique<ExportPictureRenderer>(VulkanContext::Queue::Graphics, nullptr), VulkanContext::Queue::Graphics, context) {
        SceneFrameSource::Settings settings;
        settings.renderSize = {160, 90};
        source.setSettings(settings);
    }
    QImage shown(const EffectStack& stack, std::size_t slot = 0) {
        const EffectChain chain = stack.chain(contextOf({160, 90}));
        require(slot < chain.media().size(), "the graph asks for a render");
        const auto frame = source.frame(chain.media()[slot], footageOf(chain.media()[slot].worn()));
        require(frame && frame->deviceImage, source.lastError());
        QString error;
        return frame->deviceImage->readback(&error);
    }
    SceneFrameSource source;
};

int cube(EffectStack& stack, float x, float z, float opacity = 1.0F) {
    const int mesh = add(stack, "scene3d.mesh");
    std::vector<float>& values = const_cast<EffectInstance&>(stack.instances()[static_cast<std::size_t>(stack.indexOfNode(mesh))]).values;
    values[SceneValues::TranslateX] = x;
    values[SceneValues::TranslateZ] = z;
    values[SceneValues::MeshSurface + SceneValues::SurfaceAlphaMode] = static_cast<float>(opacity < 1.0F ? SurfaceAlpha::Blend : SurfaceAlpha::Opaque);
    values[SceneValues::MeshSurface + SceneValues::SurfaceOpacity] = opacity;
    values[SceneValues::MeshSurface + SceneValues::SurfaceCulling] = static_cast<float>(CullingMode::DoubleSided);
    return mesh;
}
int render(EffectStack& stack, int scene) {
    const int node = add(stack, "scene3d.render");
    wire(stack, scene, node);
    return node;
}

void testGraphs(const std::shared_ptr<VulkanContext>& context) {
    Graph graph(context);
    // Two renders that go through each other, joined, are one scene.
    for (const float opacity : {1.0F, 0.4F}) {
        EffectStack joined;
        const int merge = add(joined, "deep.merge");
        wire(joined, render(joined, cube(joined, 0.0F, 0.0F, opacity)), merge);
        wire(joined, render(joined, cube(joined, 0.6F, -0.3F, opacity)), merge, EffectPorts::Second);
        wire(joined, merge, EffectStack::MediaOut);
        EffectStack one;
        const int both = add(one, "scene3d.merge");
        wire(one, cube(one, 0.0F, 0.0F, opacity), both);
        wire(one, cube(one, 0.6F, -0.3F, opacity), both, EffectPorts::Second);
        const int all = render(one, both);
        wire(one, all, EffectStack::MediaOut);
        const EffectChain chain = joined.chain(contextOf({160, 90}));
        check(chain.media().size() == 1 && chain.media().front().deep && chain.media().front().deep->nodes.size() == 3, "one request for the deep graph");
        const QImage a = graph.shown(joined);
        const QImage b = graph.shown(one);
        // Samples sit at the centre of a pixel, the picture of the renderer is
        // smoothed: along the edges they differ, on the faces they may not.
        std::size_t faces = 0;
        std::size_t off = 0;
        const auto differ = [](const Pixel& p, const Pixel& q) { return std::abs(p[0] * p[3] - q[0] * q[3]) > 0.02F || std::abs(p[3] - q[3]) > 0.02F; };
        for (int y = 1; y + 1 < a.height(); ++y) {
            for (int x = 1; x + 1 < a.width(); ++x) {
                const Pixel q = pixelAt(b, x, y);
                bool edge = q[3] <= 0.0F;
                for (int i = 0; i < 9 && !edge; ++i) {
                    edge = differ(q, pixelAt(b, x + i % 3 - 1, y + i / 3 - 1));
                }
                faces += edge ? 0 : 1;
                off += !edge && differ(pixelAt(a, x, y), q) ? 1 : 0;
            }
        }
        check(faces > 500 && off == 0, QStringLiteral("opacity %1: %2 of %3 pixels on faces differ from one scene").arg(opacity).arg(off).arg(faces));
        const auto statistics = graph.source.statistics();
        graph.shown(joined);
        check(graph.source.statistics().renders == statistics.renders, "asked again it comes from the cache");

        // The samples for a file.
        const std::shared_ptr<const DeepRecipe> samples = joined.deepAtOutput(contextOf({160, 90}));
        require(samples != nullptr, "samples at Media Out");
        EffectChain asked;
        asked.appendDeep(samples, SceneLayer::Picture, MediaFit::InPlace);
        DeepImage image;
        QString error;
        require(graph.source.samples(asked.media().front(), footageOf(samples->pictures), &image, &error), error);
        check(image.isValid() && image.width == 160 && pixelOf(image, 74, 45).size() == (opacity < 1.0F ? 2U : 1U), "and they are there");
    }

    // Every deep node in a row; its distance as a layer behind it.
    EffectStack chainOfAll;
    const int first = render(chainOfAll, cube(chainOfAll, 0.0F, 0.0F, 0.5F));
    int at = first;
    for (const char* id : {"deep.colorcorrect", "deep.recolor", "deep.transform", "deep.crop"}) {
        const int next = add(chainOfAll, id);
        wire(chainOfAll, at, next);
        if (QLatin1String(id) == QLatin1String("deep.recolor")) {
            wire(chainOfAll, first, next, EffectPorts::Second); // its own colours, flat
        }
        at = next;
    }
    const int flat = add(chainOfAll, "deep.toimage");
    wire(chainOfAll, at, flat);
    wire(chainOfAll, flat, EffectStack::MediaOut);
    const Pixel neutral = pixelAt(graph.shown(chainOfAll), 80, 45);
    EffectStack alone;
    const int bare = render(alone, cube(alone, 0.0F, 0.0F, 0.5F));
    wire(alone, bare, EffectStack::MediaOut);
    const Pixel plain = pixelAt(graph.shown(alone), 80, 45);
    check(plain[3] > 0.7F && near(neutral, plain, 4e-3F), "a row of untouched nodes changes nothing: " + text(neutral) + ", " + text(plain));

    // A bypassed node hands on what it gets; one that reads itself ends.
    EffectStack bypassed;
    const int crop = add(bypassed, "deep.crop");
    wire(bypassed, render(bypassed, cube(bypassed, 0.0F, 0.0F)), crop);
    wire(bypassed, crop, EffectStack::MediaOut);
    const_cast<EffectInstance&>(bypassed.instances()[static_cast<std::size_t>(bypassed.indexOfNode(crop))]).enabled = false;
    check(bypassed.deepAtOutput(contextOf({160, 90}))->nodes.size() == 1, "a bypassed crop is no step");
    EffectStack open;
    const int lonely = add(open, "deep.merge");
    wire(open, lonely, EffectStack::MediaOut);
    check(open.deepAtOutput(contextOf({160, 90})) == nullptr && open.chain(contextOf({160, 90})).media().empty(), "open inputs: nothing, no render");
    EffectStack picture;
    const int blur = add(picture, "blur.gaussian");
    wire(picture, EffectStack::MediaIn, blur);
    wire(picture, blur, EffectStack::MediaOut);
    check(picture.deepAtOutput(contextOf({160, 90})) == nullptr, "a picture at Media Out has no samples to write");
    const int converted = add(picture, "deep.fromimage");
    wire(picture, blur, converted);
    wire(picture, converted, EffectStack::MediaOut);
    const auto recipe = picture.deepAtOutput(contextOf({160, 90}));
    check(recipe && recipe->nodes.size() == 1 && recipe->nodes[0].op == DeepOp::Picture && recipe->pictures.size() == 2, "a picture as samples: colours and distances");

    // A project from before.
    QJsonObject node{{QStringLiteral("id"), QStringLiteral("composite.deepmerge")}, {QStringLiteral("node"), 1}, {QStringLiteral("values"), QJsonArray{1.0, 1.0}}};
    const EffectStack loaded = EffectStack::fromJson(QJsonArray{node});
    check(loaded.instances().size() == 1 && loaded.instances()[0].effectId == QLatin1String("deep.merge") && loaded.instances()[0].valuesAt(0) == std::vector<float>{0.0F},
          "the Deep Merge of an older project becomes the new one, Over");
}

// --- time -------------------------------------------------------------------------

void measure(Bench& bench) {
    // UHD, four samples a pixel in each of two pictures, 66 million of 16 bytes.
    constexpr int Width = 3840;
    constexpr int Height = 2160;
    const auto cloud = [&](float r, float shift) {
        DeepImage image;
        image.width = Width;
        image.height = Height;
        image.offsets.resize(image.pixels() + 1);
        image.samples.resize(image.pixels() * 4);
        for (std::size_t i = 0; i < image.offsets.size(); ++i) {
            image.offsets[i] = static_cast<std::uint32_t>(4 * i);
        }
        for (std::size_t i = 0; i < image.samples.size(); ++i) {
            const float z = 2.0F + shift + static_cast<float>(i & 3U);
            image.samples[i] = volume(r, 0.5F, 0.25F, 0.25F, z, z + 0.75F);
        }
        return std::make_shared<const DeepImage>(std::move(image));
    };
    DeepRecipe recipe;
    recipe.nodes.resize(3);
    recipe.nodes[0].op = recipe.nodes[1].op = DeepOp::File;
    recipe.nodes[2].op = DeepOp::Merge;
    recipe.nodes[2].inputs = {0, 1};
    recipe.finalize();
    SceneDeepJob job{recipe};
    job.sources = {{nullptr, cloud(1.0F, 0.0F)}, {nullptr, cloud(0.0F, 0.4F)}};
    job.conversions.resize(3);
    QString error;
    const auto run = [&](int frames) {
        SceneDeepResult result;
        QElapsedTimer timer;
        timer.start();
        for (int i = 0; i < frames; ++i) {
            require(bench.stage.renderer->composeDeep(job, &result, &error), error);
        }
        require(!result.layers[0]->readback(&error).isNull(), error);
        return static_cast<double>(timer.nsecsElapsed()) / 1e6;
    };
    const double first = run(1); // with the upload
    const double once = run(1);
    const double more = run(9);
    const DeepImage samples = [&] {
        SceneDeepJob whole = job;
        whole.layers = 0;
        whole.samples = true;
        SceneDeepResult result;
        require(bench.stage.renderer->composeDeep(whole, &result, &error), error);
        return std::move(result.samples);
    }();
    check(samples.samples.size() == std::size_t{8} * Width * Height, "66 million samples");
    std::printf("UHD, 2 x 4 volumes a pixel, merged and flattened: %.1f ms a frame, %.0f ms the first (1 GB of samples goes up)\n",
                (more - once) / 8.0, first);

    // A render with edges: 60 cubes, every other one see-through.
    Scene3D scene;
    for (int i = 0; i < 60; ++i) {
        SurfaceMaterial material;
        material.shading = SurfaceShading::Unlit;
        material.alpha = i % 2 == 0 ? SurfaceAlpha::Opaque : SurfaceAlpha::Blend;
        material.opacity = i % 2 == 0 ? 1.0F : 0.5F;
        const auto n = static_cast<float>(i);
        scene.addMesh("cube" + std::to_string(i), MeshPrimitives::cube(), material,
                      translation({static_cast<float>(i % 10) * 0.5F - 2.25F, static_cast<float>(i / 10) * 0.45F - 1.1F, 0.1F * static_cast<float>(i % 7)}) *
                          axisRotation(1, 11.0F * n) * axisRotation(0, 7.0F * n) * scaling({0.6F, 0.6F, 0.6F}));
    }
    SceneFrameData data;
    buildFrameData(scene, evaluateWorld(scene), dark(), CameraOptics{}, Width, Height, &data);
    DeepRecipe render;
    render.nodes.resize(1);
    render.nodes[0].op = DeepOp::Scene;
    render.finalize();
    for (const auto& [taps, layers] : {std::pair{1, 1U}, std::pair{4, 1U}, std::pair{4, AllLayers}, std::pair{8, 1U}}) {
        SceneRenderJob shot{data};
        shot.deepTaps = taps;
        SceneDeepJob deep{render};
        deep.sources = {{&shot, nullptr}};
        deep.conversions.resize(1);
        deep.layers = layers;
        const auto spent = [&](int frames) {
            SceneDeepResult result;
            QElapsedTimer timer;
            timer.start();
            for (int i = 0; i < frames; ++i) {
                require(bench.stage.renderer->composeDeep(deep, &result, &error), error);
            }
            require(!result.layers[0]->readback(&error).isNull(), error);
            return static_cast<double>(timer.nsecsElapsed()) / 1e6;
        };
        spent(2);
        const double one = spent(1);
        std::printf("UHD, a deep render of 60 cubes, %d taps%s: %.1f ms\n", taps, layers == 1U ? "" : ", all layers", (spent(21) - one) / 20.0);
    }
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    if (ExrFile::available()) {
        testFiles();
        testNumbers();
    }
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (!context) {
        std::printf("deep_compositing_tests, GPU part skipped: %s\n", qPrintable(error));
        return fxtest::finish("deep_compositing_tests");
    }
    Bench bench(context);
    testFlatten(bench);
    testMerge(bench);
    testMaps(bench);
    testScene(bench);
    testCoverage(bench);
    testShares(bench);
    testGraphs(context);
    measure(bench);
    return fxtest::finish("deep_compositing_tests");
}

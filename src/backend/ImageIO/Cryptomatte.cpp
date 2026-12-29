#include "Cryptomatte.h"

#include "backend/Concurrency/Parallel.h"

#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace {

using namespace Cryptomatte;

std::uint32_t bitsOf(float value) noexcept {
    std::uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    return bits;
}

// Two decimals at the end: the number of the layer.
int numberOf(const std::string& layer, const std::string& set) {
    if (layer.size() != set.size() + 2 || layer.compare(0, set.size(), set) != 0) {
        return -1;
    }
    const char tens = layer[layer.size() - 2];
    const char ones = layer[layer.size() - 1];
    return tens >= '0' && tens <= '9' && ones >= '0' && ones <= '9' ? (tens - '0') * 10 + ones - '0' : -1;
}

// Bright and apart for neighbouring ids.
std::array<float, 3> colourOf(std::uint32_t id) noexcept {
    const std::uint32_t mixed = id * 2654435761U;
    const float hue = static_cast<float>(mixed >> 16) / 65536.0F * 6.0F;
    const float value = 0.35F + 0.5F * static_cast<float>(mixed & 0xFFU) / 255.0F;
    const auto channel = [&](float shift) {
        const float at = std::fmod(hue + shift, 6.0F);
        return value * (0.2F + 0.8F * std::clamp(std::abs(at - 3.0F) - 1.0F, 0.0F, 1.0F));
    };
    return {channel(0.0F), channel(4.0F), channel(2.0F)};
}

} // namespace

std::vector<const ExrLayer*> Cryptomatte::ranksOf(const ExrInfo& info, const std::string& set) {
    std::vector<const ExrLayer*> ranks;
    for (int number = 0;; ++number) {
        const auto found = std::find_if(info.layers.begin(), info.layers.end(), [&](const ExrLayer& layer) { return numberOf(layer.name, set) == number; });
        if (found == info.layers.end()) {
            return ranks;
        }
        ranks.push_back(&*found);
    }
}

bool Cryptomatte::read(const std::string& path, const ExrInfo& info, const Request& request, float* rgba, std::string* error) {
    const ExrWindow raster = info.raster();
    const auto row = static_cast<std::size_t>(raster.width) * 4;
    if (request.kind == Request::Kind::Place) {
        parallelFor(raster.height, [&](int from, int to) {
            for (int y = from; y < to; ++y) {
                float* pixel = rgba + static_cast<std::size_t>(y) * row;
                for (int x = 0; x < raster.width; ++x, pixel += 4) {
                    pixel[0] = static_cast<float>(x) + 0.5F;
                    pixel[1] = static_cast<float>(y) + 0.5F;
                    pixel[2] = pixel[3] = 1.0F;
                }
            }
        });
        return true;
    }
    const std::vector<const ExrLayer*> ranks = ranksOf(info, request.set.toStdString());
    if (ranks.empty()) {
        *error = "The file has no Cryptomatte \"" + request.set.toStdString() + "\".";
        return false;
    }
    std::fill_n(rgba, row * static_cast<std::size_t>(raster.height), 0.0F);
    const bool colours = request.kind == Request::Kind::Colours;
    if (!colours && request.ids.empty()) {
        return true;
    }
    std::vector<float> read(row * static_cast<std::size_t>(raster.height));
    for (const ExrLayer* layer : ranks) {
        if (!ExrFile::read(path, info, *layer, read.data(), row, error)) {
            return false;
        }
        // A layer holds two ranks, the last one maybe only one.
        const int pairs = layer->channels[3].empty() ? 1 : 2;
        parallelFor(raster.height, [&](int from, int to) {
            for (std::size_t at = static_cast<std::size_t>(from) * row; at < static_cast<std::size_t>(to) * row; at += 4) {
                for (std::size_t pair = 0; pair < static_cast<std::size_t>(pairs); ++pair) {
                    const float coverage = read[at + pair * 2 + 1];
                    if (!(coverage > 0.0F)) {
                        continue;
                    }
                    const std::uint32_t id = bitsOf(read[at + pair * 2]);
                    if (colours) {
                        const std::array<float, 3> colour = id == 0 ? std::array<float, 3>{} : colourOf(id);
                        for (std::size_t channel = 0; channel < 3; ++channel) {
                            rgba[at + channel] += colour[channel] * coverage;
                        }
                    } else if (std::binary_search(request.ids.begin(), request.ids.end(), id)) {
                        rgba[at] += coverage;
                    }
                }
            }
        });
    }
    parallelFor(raster.height, [&](int from, int to) {
        for (std::size_t at = static_cast<std::size_t>(from) * row; at < static_cast<std::size_t>(to) * row; at += 4) {
            if (colours) {
                rgba[at + 3] = 1.0F;
            } else {
                // Coverages add up to 1 but for their rounding.
                rgba[at] = rgba[at + 1] = rgba[at + 2] = rgba[at + 3] = std::min(rgba[at], 1.0F);
            }
        }
    });
    return true;
}

std::optional<std::uint32_t> Cryptomatte::idAt(const std::string& path, const ExrInfo& info, const std::string& set, int x, int y, std::string* error) {
    const ExrWindow raster = info.raster();
    const std::vector<const ExrLayer*> ranks = ranksOf(info, set);
    if (ranks.empty() || x < 0 || y < 0 || x >= raster.width || y >= raster.height) {
        return std::nullopt;
    }
    // The ranks are sorted by coverage: the first says it.
    const auto row = static_cast<std::size_t>(raster.width) * 4;
    std::vector<float> read(row * static_cast<std::size_t>(raster.height));
    if (!ExrFile::read(path, info, *ranks.front(), read.data(), row, error)) {
        return std::nullopt;
    }
    const float* pixel = read.data() + static_cast<std::size_t>(y) * row + static_cast<std::size_t>(x) * 4;
    const bool second = !ranks.front()->channels[3].empty() && pixel[3] > pixel[1];
    const float coverage = second ? pixel[3] : pixel[1];
    const std::uint32_t id = bitsOf(second ? pixel[2] : pixel[0]);
    return coverage > 0.0F && id != 0 ? std::make_optional(id) : std::nullopt;
}

QString Cryptomatte::nameOf(const std::string& path, const QString& set, std::uint32_t id) {
    std::string inside;
    std::string beside;
    std::string error;
    if (!ExrFile::cryptoManifest(path, set.toStdString(), &inside, &beside, &error)) {
        return {};
    }
    QByteArray json = QByteArray::fromStdString(inside);
    if (json.isEmpty() && !beside.empty()) {
        // A file beside the picture, by its name alone: no path out of a file is followed.
        const QFileInfo picture(QString::fromStdString(path));
        QFile file(picture.path() + QLatin1Char('/') + QFileInfo(QString::fromStdString(beside)).fileName());
        constexpr qint64 Most = 256LL << 20;
        if (file.size() > Most || !file.open(QIODevice::ReadOnly)) {
            return {};
        }
        json = file.readAll();
    }
    const QJsonObject names = QJsonDocument::fromJson(json).object();
    const QString wanted = hexOf(id);
    for (auto entry = names.begin(); entry != names.end(); ++entry) {
        if (entry.value().toString().compare(wanted, Qt::CaseInsensitive) == 0) {
            return entry.key();
        }
    }
    return {};
}

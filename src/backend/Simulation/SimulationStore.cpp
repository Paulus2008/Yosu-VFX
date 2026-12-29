#include "SimulationStore.h"

#include "Rigid/RigidFiles.h"
#include "SimulationFile.h"
#include "backend/ImageIO/MediaAddress.h"

#include <QByteArray>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QObject>
#include <QSaveFile>
#include <QStandardPaths>

#include <algorithm>
#include <thread>
#include <chrono>
#include <iterator>

namespace {

QString frameName(std::int32_t step) { return QStringLiteral("frame_%1.yosusim").arg(step, 6, 10, QLatin1Char('0')); }
QString bodiesName(std::int32_t step) { return QStringLiteral("bodies_%1.yosusim").arg(step, 6, 10, QLatin1Char('0')); }
QString shapeName(std::uint64_t key) { return QStringLiteral("shape_%1.yosusim").arg(key, 16, 16, QLatin1Char('0')); }
// Of a frame with more particles than the viewer takes: some of them.
QString previewName(std::int32_t step) { return QStringLiteral("preview_%1.yosusim").arg(step, 6, 10, QLatin1Char('0')); }
const QString IndexName = QStringLiteral("index.json");

// A drive that is busy, full or away for a moment does not end a bake of hours: the file
// is written again from its beginning, after a tenth of a second, four and sixteen.
constexpr int WriteTries = 4;
template <typename Write>
bool writeFile(const QString& path, const Write& write, QString* error) {
    for (int attempt = 1;; ++attempt) {
        QFile file(path);
        QString failed;
        if (file.open(QIODevice::ReadWrite | QIODevice::Truncate) && write(file, &failed) && file.flush()) {
            return true;
        }
        if (attempt == WriteTries) {
            *error = failed.isEmpty() ? QObject::tr("Cannot write the simulation: %1").arg(file.errorString()) : failed;
            file.close();
            QFile::remove(path); // half a frame is of no use
            return false;
        }
        file.close();
        std::this_thread::sleep_for(std::chrono::milliseconds(25 << (2 * attempt)));
    }
}
bool writeFile(const QString& path, const QByteArray& content, QString* error) {
    return writeFile(path, [&content](QFile& file, QString*) { return file.write(content) == content.size(); }, error);
}

} // namespace

SimulationStore::SimulationStore(QString directory) { setDirectory(directory); }

SimulationStore& SimulationStore::shared() {
    static SimulationStore store{QString()};
    return store;
}
void SimulationStore::configureShared(const QString& directory) {
    shared().setDirectory(directory);
    ContainerBakes::use(&shared());
}

void SimulationStore::setDirectory(const QString& directory) {
    const QString base = directory.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation) : directory;
    const std::lock_guard<std::mutex> lock(mutex_);
    const QString whole = QDir(base).filePath(QStringLiteral("YosuVFX Simulations"));
    if (whole != directory_) {
        directory_ = whole;
        known_.clear();
        listed_ = false;
        ++revision_;
    }
}
QString SimulationStore::directory() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return directory_;
}
std::uint64_t SimulationStore::revision() const noexcept { return revision_.load(std::memory_order_relaxed); }

QString SimulationStore::pathOf(std::uint64_t identity) const {
    return QDir(directory()).filePath(QStringLiteral("%1").arg(identity, 16, 16, QLatin1Char('0')));
}

SimulationStore::Bake SimulationStore::find(std::uint64_t identity) const {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        const auto known = std::find_if(known_.begin(), known_.end(), [identity](const Bake& bake) { return bake.identity == identity; });
        if (known != known_.end()) {
            return *known;
        }
    }
    const std::uint64_t before = revision();
    Bake bake;
    QFile file(QDir(pathOf(identity)).filePath(IndexName));
    if (file.open(QIODevice::ReadOnly)) {
        const QJsonObject index = QJsonDocument::fromJson(file.readAll()).object();
        bake.identity = identity;
        // Of an earlier format: baked again.
        const bool readable = index.value(QStringLiteral("format")).toInt() == static_cast<int>(SimulationFile::Version);
        bake.last = readable ? index.value(QStringLiteral("last")).toInt(-1) : -1;
        bake.owner = index.value(QStringLiteral("owner")).toString();
        bake.locked = index.value(QStringLiteral("locked")).toBool();
        bake.bodies = index.value(QStringLiteral("bodies")).toBool();
        bake.bytes = static_cast<std::uint64_t>(index.value(QStringLiteral("bytes")).toDouble());
        bake.first = index.value(QStringLiteral("first")).toInteger();
        const QJsonArray pictures = index.value(QStringLiteral("pictures")).toArray();
        for (const QJsonValue& value : pictures) {
            const QJsonObject output = value.toObject();
            bake.pictures.push_back({output.value(QStringLiteral("slot")).toInt(), output.value(QStringLiteral("deep")).toBool(),
                                     output.value(QStringLiteral("layers")).toVariant().toStringList()});
        }
        if (bake) {
            const std::lock_guard<std::mutex> lock(mutex_);
            // Not one that was removed while it was read.
            if (before == revision_ && std::none_of(known_.begin(), known_.end(), [identity](const Bake& b) { return b.identity == identity; })) {
                known_.push_back(bake);
            }
        }
    }
    return bake;
}

std::vector<SimulationStore::Bake> SimulationStore::bakesOf(const QString& owner) const {
    bool listed = false;
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        listed = listed_;
    }
    if (!listed) {
        const QStringList folders = QDir(directory()).entryList(QDir::Dirs | QDir::NoDotAndDotDot);
        for (const QString& name : folders) {
            bool ok = false;
            if (const std::uint64_t identity = name.toULongLong(&ok, 16); ok) {
                find(identity);
            }
        }
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    listed_ = true;
    std::vector<Bake> bakes;
    std::copy_if(known_.begin(), known_.end(), std::back_inserter(bakes), [&owner](const Bake& bake) { return bake.owner == owner; });
    return bakes;
}

std::shared_ptr<const SimulationFrame> SimulationStore::load(std::uint64_t identity, std::int32_t step, QString* error, bool preview) const {
    const Bake bake = find(identity);
    if (!bake) {
        *error = QObject::tr("The simulation is not baked.");
        return nullptr;
    }
    step = std::clamp(step, 0, bake.last);
    const QDir folder(pathOf(identity));
    const QString smaller = folder.filePath(previewName(step));
    const QString path = preview && QFile::exists(smaller) ? smaller : folder.filePath(frameName(step));
    const std::shared_ptr<const SimulationFrame> frame = SimulationFile::read(path, false, error);
    if (frame && frame->step != step) {
        *error = QObject::tr("The baked simulation is damaged.");
        return nullptr;
    }
    return frame;
}

RigidSolidHandle SimulationStore::solid(std::uint64_t identity, std::uint64_t key) const {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& [known, held] : solids_) {
            if (RigidSolidHandle solid = known == key ? held.lock() : nullptr) {
                return solid;
            }
        }
    }
    QFile file(QDir(pathOf(identity)).filePath(shapeName(key)));
    RigidSolidHandle solid = file.open(QIODevice::ReadOnly) ? RigidFiles::unpackSolid(file.readAll()) : nullptr;
    if (solid) {
        const std::lock_guard<std::mutex> lock(mutex_);
        solids_.erase(std::remove_if(solids_.begin(), solids_.end(), [](const auto& entry) { return entry.second.expired(); }), solids_.end());
        solids_.emplace_back(key, solid);
    }
    return solid;
}

RigidFrameHandle SimulationStore::loadBodies(std::uint64_t identity, std::int32_t step, QString* error) const {
    const Bake bake = find(identity);
    QFile file(QDir(pathOf(identity)).filePath(bodiesName(std::clamp(step, 0, std::max(bake.last, 0)))));
    auto frame = std::make_shared<RigidFrame>();
    if (!bake || !file.open(QIODevice::ReadOnly) ||
        !RigidFiles::unpackFrame(file.readAll(), [&](std::uint64_t key) { return solid(identity, key); }, frame.get())) {
        *error = QObject::tr("The rigid bodies of the baked simulation are damaged.");
        return nullptr;
    }
    return frame;
}

QString SimulationStore::pictureAddress(const Bake& bake, int slot, const FrameRate& rate) const {
    MediaAddress address;
    address.path = QDir(pathOf(bake.identity)).filePath(QStringLiteral("picture_%1.%06d.exr").arg(slot));
    address.rate = rate;
    address.first = 0; // its frames are those of the source
    address.last = static_cast<int>(bake.first + bake.last);
    address.baked = true;
    return address.toString();
}

QString SimulationStore::pictureFile(std::uint64_t identity, int slot, std::int64_t frame) const {
    return QDir(pathOf(identity)).filePath(QStringLiteral("picture_%1.%2.exr").arg(slot).arg(frame, 6, 10, QLatin1Char('0')));
}

bool SimulationStore::begin(std::uint64_t identity, QString* error) {
    remove(identity);
    if (!QDir().mkpath(pathOf(identity))) {
        *error = QObject::tr("Cannot create the folder for the simulation: %1").arg(pathOf(identity));
        return false;
    }
    return true;
}

bool SimulationStore::write(std::uint64_t identity, const SimulationFrame& frame, QString* error) {
    const QDir folder(pathOf(identity));
    const auto write = [&](const QString& path, const SimulationFrame& content) {
        return writeFile(path, [&content](QFile& file, QString* failed) { return SimulationFile::write(file, content, failed); }, error);
    };
    const std::shared_ptr<const SimulationFrame> whole(std::shared_ptr<const SimulationFrame>(), &frame);
    if (!write(folder.filePath(frameName(frame.step)), frame)) {
        return false;
    }
    if (frame.particles() <= MostPreviewParticles) {
        return true;
    }
    const std::shared_ptr<const SimulationFrame> preview = SimulationFile::thinned(whole, MostPreviewParticles, error);
    return preview && write(folder.filePath(previewName(frame.step)), *preview);
}

bool SimulationStore::writeBodies(std::uint64_t identity, const RigidFrame& frame, QString* error) {
    const QDir folder(pathOf(identity));
    for (const RigidSolidHandle& solid : frame.layout->solids) { // each once
        const QString path = folder.filePath(shapeName(solid->key));
        if (!QFile::exists(path) && !writeFile(path, RigidFiles::packSolid(*solid), error)) {
            return false;
        }
    }
    return writeFile(folder.filePath(bodiesName(frame.step)), RigidFiles::packFrame(frame), error);
}

bool SimulationStore::finish(const Bake& bake, QString* error) {
    const QDir folder(pathOf(bake.identity));
    Bake whole = bake;
    whole.bytes = 0;
    for (const Bake::Pictures& output : bake.pictures) {
        for (std::int64_t frame = bake.first; frame <= bake.first + bake.last; ++frame) {
            const QFileInfo info(pictureFile(bake.identity, output.slot, frame));
            if (!info.exists()) {
                *error = QObject::tr("The bake is not complete: frame %1 is missing.").arg(frame);
                return false;
            }
            whole.bytes += static_cast<std::uint64_t>(info.size());
        }
    }
    for (std::int32_t step = 0; step <= bake.last && bake.pictures.empty(); ++step) {
        const QFileInfo info(folder.filePath(frameName(step)));
        if (!info.exists()) {
            *error = QObject::tr("The bake is not complete: frame %1 is missing.").arg(step);
            return false;
        }
        whole.bytes += static_cast<std::uint64_t>(info.size() + QFileInfo(folder.filePath(previewName(step))).size());
        const QFileInfo bodies(folder.filePath(bodiesName(step)));
        if (bake.bodies && !bodies.exists()) {
            *error = QObject::tr("The bake is not complete: frame %1 is missing.").arg(step);
            return false;
        }
        whole.bytes += bake.bodies ? static_cast<std::uint64_t>(bodies.size()) : 0;
    }
    for (const QFileInfo& shape : folder.entryInfoList({QStringLiteral("shape_*.yosusim")}, QDir::Files)) {
        whole.bytes += static_cast<std::uint64_t>(shape.size());
    }
    if (!writeIndex(whole, error)) {
        return false;
    }
    if (!whole.owner.isEmpty()) {
        for (const Bake& other : bakesOf(whole.owner)) {
            if (other.identity != whole.identity && !other.locked) {
                remove(other.identity);
            }
        }
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    known_.erase(std::remove_if(known_.begin(), known_.end(), [&whole](const Bake& b) { return b.identity == whole.identity; }), known_.end());
    known_.push_back(whole);
    ++revision_;
    return true;
}

bool SimulationStore::writeIndex(const Bake& bake, QString* error) const {
    QSaveFile index(QDir(pathOf(bake.identity)).filePath(IndexName)); // whole or not at all
    QJsonArray pictures;
    for (const Bake::Pictures& output : bake.pictures) {
        pictures.append(QJsonObject{{QStringLiteral("slot"), output.slot}, {QStringLiteral("deep"), output.deep},
                                    {QStringLiteral("layers"), QJsonArray::fromStringList(output.layers)}});
    }
    const QJsonObject content{{QStringLiteral("format"), static_cast<int>(SimulationFile::Version)},
                              {QStringLiteral("last"), bake.last},
                              {QStringLiteral("owner"), bake.owner},
                              {QStringLiteral("locked"), bake.locked},
                              {QStringLiteral("bodies"), bake.bodies},
                              {QStringLiteral("first"), static_cast<qint64>(bake.first)},
                              {QStringLiteral("pictures"), pictures},
                              {QStringLiteral("bytes"), static_cast<double>(bake.bytes)}};
    if (!index.open(QIODevice::WriteOnly) || index.write(QJsonDocument(content).toJson()) < 0 || !index.commit()) {
        *error = QObject::tr("Cannot write the simulation: %1").arg(index.errorString());
        return false;
    }
    return true;
}

bool SimulationStore::lock(std::uint64_t identity, bool locked, QString* error) {
    Bake bake = find(identity);
    if (!bake) {
        *error = QObject::tr("The simulation is not baked.");
        return false;
    }
    if (bake.locked == locked) {
        return true;
    }
    bake.locked = locked;
    if (!writeIndex(bake, error)) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    for (Bake& known : known_) {
        known = known.identity == identity ? bake : known;
    }
    return true;
}

void SimulationStore::remove(std::uint64_t identity) {
    const QString path = pathOf(identity);
    QDir folder(path);
    folder.remove(IndexName); // first: half a bake never counts
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        known_.erase(std::remove_if(known_.begin(), known_.end(), [identity](const Bake& b) { return b.identity == identity; }), known_.end());
        ++revision_;
    }
    if (!folder.exists()) {
        return;
    }
    // Only what a bake writes.
    const QStringList frames = folder.entryList({QStringLiteral("*.yosusim"), QStringLiteral("*.fxsim"), QStringLiteral("picture_*.exr"),
                                                 QStringLiteral("rendered_*.exr")},
                                                QDir::Files); // .fxsim: of version 1
    for (const QString& name : frames) {
        folder.remove(name);
    }
    QDir().rmdir(path);
}

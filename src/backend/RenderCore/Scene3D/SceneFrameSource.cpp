#include "SceneFrameSource.h"

#include "backend/Memory/MemoryTierManager.h"
#include "backend/RenderCore/Device/DriverGuard.h"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

bool sameColor(const ColorTransformRequest& a, const ColorTransformRequest& b) {
    return a.inputColorSpace == b.inputColorSpace && a.workingColorSpace == b.workingColorSpace;
}

std::shared_ptr<const VideoFrameDescriptor> describe(const std::shared_ptr<const DeviceImage>& image) {
    auto descriptor = std::make_shared<VideoFrameDescriptor>();
    descriptor->size = image->size();
    descriptor->pixelLayout = VideoFrameDescriptor::PixelLayout::PackedRgba;
    descriptor->sampleBits = image->bitsPerChannel();
    descriptor->colorState = VideoFrameDescriptor::ColorState::Working;
    descriptor->deviceImage = image;
    return descriptor;
}

// Which pixels a frame holds. A decoded one is known by its time (its file is in
// the chain), all others by where they are.
void addFrame(Hasher64& hasher, const VideoFrameDescriptor* frame) {
    hasher.add(frame != nullptr);
    if (!frame) {
        return;
    }
    hasher.add(frame->ptsUs);
    hasher.add(frame->size.width());
    hasher.add(frame->size.height());
    hasher.add(frame->conversionScale());
    if (frame->ptsUs < 0) {
        const void* pixels = frame->deviceImage            ? static_cast<const void*>(frame->deviceImage.get())
                             : !frame->planeData.isEmpty() ? static_cast<const void*>(frame->planeData.constData())
                                                           : static_cast<const void*>(frame->externalPlanes[0]);
        hasher.add(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(pixels)));
    }
}

} // namespace

SceneFrameSource::SceneFrameSource(std::unique_ptr<ScenePictureRenderer> pictures, VulkanContext::Queue queue,
                                   std::shared_ptr<VulkanContext> context, SimulationStore& bakes)
    : context_(std::move(context)), queue_(queue), pictureRenderer_(std::move(pictures)), bakes_(bakes), rigid_(*assets_, bakes),
      meshes_([this](const SimulationMeshCache::Wish& wish, const std::function<bool()>& goesOn, QString* error) {
          if (!createRenderer(error)) {
              return SimulationMeshesHandle();
          }
          std::shared_ptr<VulkanSceneRenderer> renderer;
          {
              const std::lock_guard<std::mutex> lock(creating_);
              renderer = renderer_;
          }
          return renderer ? renderer->meshes(*wish.recipe, *this, wish.pictures, wish.content, goesOn, error) : nullptr;
      }) {}

SceneFrameSource::~SceneFrameSource() = default;

void SceneFrameSource::setSettings(const Settings& settings) {
    std::lock_guard<std::mutex> lock(mutex_);
    const bool overlayChanged = settings.overlay.grid != settings_.overlay.grid ||
                                settings.overlay.axes != settings_.overlay.axes ||
                                settings.overlay.gridHalfLines != settings_.overlay.gridHalfLines ||
                                settings.overlay.gridSpacing != settings_.overlay.gridSpacing;
    const bool viewChanged = settings.defaultCamera != settings_.defaultCamera ||
                             settings.import.assumed != settings_.import.assumed ||
                             settings.import.computeMissingNormals != settings_.import.computeMissingNormals ||
                             settings.defaultPrecision != settings_.defaultPrecision;
    const bool colorChanged = !sameColor(settings.color, settings_.color);
    settings_ = settings;
    rigid_.setImport(settings_.import);
    {
        const std::lock_guard<std::mutex> stepping(steps_.mutex);
        if (viewChanged) {
            steps_.stepper.reset();
        }
        steps_.import = settings_.import;
        steps_.aspect = static_cast<float>(settings_.renderSize.width()) / static_cast<float>(std::max(settings_.renderSize.height(), 1));
    }
    if (colorChanged) {
        colorReady_ = false;
        pictures_.clear();
    }
    overlayDirty_ = overlayDirty_ || overlayChanged;
    if (overlayChanged || viewChanged || colorChanged) {
        // Not part of the key (default camera, overlay geometry, colour): start over.
        cache_.clear();
    }
    views_ += viewChanged || colorChanged ? 1 : 0;
}

SceneFrameSource::Settings SceneFrameSource::settings() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return settings_;
}

SceneFrameSource::Statistics SceneFrameSource::statistics() const {
    std::lock_guard<std::mutex> lock(mutex_);
    Statistics result = statistics_;
    result.simulationSteps = renderer_ ? renderer_->statistics().simulationSteps : 0;
    return result;
}

QString SceneFrameSource::lastError() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return lastError_;
}

std::shared_ptr<const VideoFrameDescriptor> SceneFrameSource::frame(const EffectMediaRequest& request,
                                                                    const SceneFootage& footage, QString* missing) {
    // One render at a time (the GPU renderer is serial anyway); lookups of
    // cached pictures are cheap.
    const std::lock_guard<std::mutex> lock(mutex_);
    ++call_;
    renew();
    missing_.clear();
    Frame layer = layerOf(request, footage);
    if (missing) {
        *missing = missing_;
    }
    trimCaches();
    return layer;
}

ScenePictures SceneFrameSource::pictures(const SceneRecipe& recipe, const SceneFootage& footage) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ++call_;
    renew();
    std::vector<Frame> used;
    ScenePictures pictures = picturesOf(recipe, footage, &used);
    if (std::any_of(recipe.nodes.begin(), recipe.nodes.end(), [](const SceneRecipeNode& node) { return !node.text.empty() || node.simulation; })) {
        addFiles(recipe, *evaluateRecipe(recipe, *assets_, settings_.import).scene, &pictures);
    }
    trimCaches();
    return pictures;
}

namespace {
const EffectChain& shownAsItIs() {
    static const EffectChain chain = [] {
        EffectChain made;
        made.appendMedia({QStringLiteral("file"), 0}, MediaFit::InPlace);
        return made;
    }();
    return chain;
}
} // namespace

void SceneFrameSource::setPicturesReady(std::function<void()> ready) {
    const std::lock_guard<std::mutex> lock(mutex_);
    picturesReady_ = std::move(ready);
}

void SceneFrameSource::addFiles(const SceneRecipe& recipe, const Scene3D& scene, ScenePictures* pictures) {
    if (scene.files.empty() || !pictureRenderer_) {
        return;
    }
    pictures->images.resize(recipe.pictures.size());
    pictures->aspects.resize(recipe.pictures.size(), 0.0F);
    const auto known = [this](std::uint64_t identity) {
        return std::find_if(pictures_.begin(), pictures_.end(), [identity](const Picture& entry) { return entry.identity == identity; });
    };
    std::vector<SceneFile> missing;
    for (const SceneFile& file : scene.files) {
        const std::uint64_t identity = SceneFilePictures::identityOf(file);
        if (known(identity) == pictures_.end() && std::find(unreadable_.begin(), unreadable_.end(), identity) == unreadable_.end()) {
            missing.push_back(file);
        }
    }
    files_.start(missing, picturesReady_); // all at once, then one after the other
    Hasher64 hasher(pictures->identity);
    for (const SceneFile& file : scene.files) {
        const std::uint64_t identity = SceneFilePictures::identityOf(file);
        const Picture* made = nullptr;
        if (const auto found = known(identity); found != pictures_.end()) {
            found->lastUsed = call_;
            made = &*found;
        } else if (SceneFilePictures::Picture read; files_.take(file, !picturesReady_, &read)) {
            made = read.frame ? render(identity, shownAsItIs(), {read.frame}, file.data) : nullptr;
            if (made) {
                Picture& own = pictures_.back();
                own.footage.clear(); // its pixels are on the GPU
                QString error;
                if (std::shared_ptr<const DeviceImage> texture = read.small && ensureRenderer() ? renderer_->texture(own.image, &error) : nullptr) {
                    own.image.image = std::move(texture);
                    own.image.texture = true;
                }
            } else {
                unreadable_.push_back(identity);
                lastError_ = read.error.isEmpty() ? lastError_ : read.error;
            }
        }
        made = made ? made : neutral(file.normals);
        pictures->images.push_back(made ? made->image : ScenePicture{});
        pictures->aspects.push_back(made ? made->aspect : 0.0F);
        hasher.add(made ? made->identity : std::uint64_t(0));
    }
    pictures->identity = hasher.value();
}

const SceneFrameSource::Picture* SceneFrameSource::neutral(bool normals) {
    const std::uint64_t identity = normals ? 4 : 2;
    const auto known = std::find_if(pictures_.begin(), pictures_.end(), [identity](const Picture& entry) { return entry.identity == identity; });
    if (known != pictures_.end()) {
        known->lastUsed = call_;
        return &*known;
    }
    QImage pixel(1, 1, QImage::Format_RGBA8888);
    pixel.fill(normals ? QColor(128, 128, 255) : QColor(Qt::white));
    return render(identity, shownAsItIs(), {VideoFrameDescriptor::fromImage(pixel)}, true);
}

namespace {
// The file a moment has a volume from; null: a solver makes it.
const SimulationRow* fileOf(const SimulationMoment& moment, std::size_t volume) {
    const SimulationRow* row = &moment.rows[static_cast<std::size_t>(moment.volumes[volume].solver)];
    return row && row->op == SimulationOp::VolumeFile ? row : nullptr;
}
} // namespace

SimulationStep SceneFrameSource::step(const SimulationRecipe& recipe, std::int32_t step) {
    const std::vector<SimulationRow>& rows = recipe.now->rows;
    const bool debris = std::any_of(rows.begin(), rows.end(), [](const SimulationRow& row) { return row.op == SimulationOp::RigidDebris; });
    const std::vector<SimulationMoment::Volume>& volumes = recipe.now->volumes;
    const bool flowsRound = recipe.now->liquid.bodies || recipe.now->grains.bodies || recipe.now->deformer.solver >= 0 || std::any_of(volumes.begin(), volumes.end(), [](const SimulationMoment::Volume& volume) { return volume.bodies; });
    const RigidFrameHandle bodies = debris || flowsRound ? rigid_.solved(recipe, step) : nullptr;
    const std::lock_guard<std::mutex> lock(steps_.mutex);
    if (!steps_.stepper) {
        steps_.stepper = std::make_unique<SimulationStepper>(*assets_, steps_.import);
    }
    const std::int64_t frame = recipe.start + step;
    const bool follows = steps_.timeline == recipe.timeline && steps_.frame == frame - 1;
    const SimulationMoment before = step == 0 ? SimulationMoment() : follows ? std::move(steps_.moment) : recipe.timeline->at(frame - 1);
    steps_.moment = recipe.timeline->at(frame);
    steps_.timeline = recipe.timeline;
    steps_.frame = frame;
    SimulationStep made = steps_.stepper->step(recipe, steps_.moment, step == 0 ? nullptr : &before, steps_.aspect, bodies.get());
    for (std::size_t i = 0; i < made.volumes.size(); ++i) {
        const SimulationRow* file = fileOf(steps_.moment, i);
        if (!file) {
            continue;
        }
        made.volumes[i].file = steps_.files.identity(*file, recipe.voxelShare, step);
        made.volumes[i].load = [this, row = *file, share = recipe.voxelShare, step] {
            const std::lock_guard<std::mutex> reading(steps_.mutex);
            QString error;
            const std::shared_ptr<const VolumeFrame> read = steps_.files.frame(row, share, step, &error);
            steps_.error = error.isEmpty() ? steps_.error : error;
            return read;
        };
    }
    return made;
}

SimulationSolver::Grids SceneFrameSource::grids(const SimulationRecipe& recipe) {
    const SimulationMoment first = recipe.timeline->at(recipe.start);
    const SimulationGrid liquid = liquidGridOf(first, recipe.voxelShare);
    std::vector<SimulationGrid> volumes = volumeGridsOf(first, recipe.voxelShare);
    for (std::size_t i = 0; i < volumes.size(); ++i) {
        if (const SimulationRow* file = fileOf(first, i)) {
            const std::lock_guard<std::mutex> lock(steps_.mutex);
            QString error;
            volumes[i] = steps_.files.grid(*file, recipe.voxelShare, &error);
            steps_.error = error.isEmpty() ? steps_.error : error;
        }
    }
    return {std::move(volumes), liquid};
}

std::shared_ptr<const SimulationFrame> SceneFrameSource::baked(const SimulationRecipe& recipe) {
    if (!bakes_.find(recipe.bake)) {
        return nullptr;
    }
    QString error;
    std::shared_ptr<const SimulationFrame> frame = played_.frame(recipe.bake, std::min(recipe.step, recipe.last), picturesReady_ != nullptr, &error);
    const std::lock_guard<std::mutex> lock(steps_.mutex);
    steps_.error = error; // damaged: simulated instead, and said
    return frame;
}

bool SceneFrameSource::bodies(const SimulationRecipe& recipe, const std::vector<ScenePicture>& pictures, bool waits, RigidFrameHandle* out) {
    const std::int32_t step = std::min(recipe.step, recipe.last);
    const RigidSolver::Advance advance = [this, pictures](const SimulationRecipe& moved, std::int32_t until, const std::function<bool()>& goesOn) {
        SimulationRecipe there = moved;
        there.step = until;
        QString error;
        const bool ok = createRenderer(&error) && renderer_->meet(there, *this, pictures, goesOn, &error);
        const std::lock_guard<std::mutex> lock(steps_.mutex);
        steps_.error = error.isEmpty() ? steps_.error : error;
        return ok;
    };
    if (!waits) {
        return rigid_.tryFrame(recipe, step, advance, out);
    }
    *out = rigid_.frame(recipe, step, advance);
    return true;
}

BodyExchange* SceneFrameSource::exchange(const SimulationRecipe& recipe) { return recipe.now && isTwoWay(*recipe.now) && !bakes_.find(recipe.bake) ? &rigid_ : nullptr; }

bool SceneFrameSource::meshes(const SimulationRecipe& recipe, const std::vector<ScenePicture>& pictures, bool waits, SimulationMeshesHandle* out) {
    out->reset();
    if (recipe.step < 0 || !recipe.now || !recipe.now->hasMeshes()) {
        return true;
    }
    const SimulationMeshCache::Wish wish = SimulationMeshCache::Wish::of(recipe, pictures, bakes_.find(recipe.bake) ? recipe.bake ^ bakes_.revision() : 0);
    if (!waits) {
        return meshes_.tryGet(wish, picturesReady_, out);
    }
    *out = meshes_.get(wish);
    return true;
}

void SceneFrameSource::noteSimulations() {
    const std::lock_guard<std::mutex> lock(steps_.mutex);
    const QString solved = rigid_.takeError();
    const QString meshed = meshes_.takeError();
    const QString error = !steps_.error.isEmpty() ? steps_.error : !solved.isEmpty() ? solved : !meshed.isEmpty() ? meshed : renderer_->simulationError();
    lastError_ = error.isEmpty() ? lastError_ : error;
    const QString drawn = renderer_->simulationError();
    missing_ = !meshed.isEmpty() ? meshed : !drawn.isEmpty() ? drawn : missing_;
    steps_.error.clear();
}

bool SceneFrameSource::simulate(const SceneRecipe& recipe, std::size_t node, const SceneFootage& footage, SimulationFrame* out, RigidFrameHandle* bodies,
                                QString* error) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ++call_;
    renew();
    std::vector<Frame> used;
    const ScenePictures pictures = picturesOf(recipe, footage, &used);
    if (node >= recipe.nodes.size() || !recipe.nodes[node].simulation) {
        *error = QObject::tr("There is no simulation.");
        return false;
    }
    SimulationRecipe fresh = *recipe.nodes[node].simulation;
    fresh.bake = 0;
    fresh.mayCoarsen = false;
    this->bodies(fresh, pictures.images, true, bodies);
    if (*bodies && fresh.now->systems.empty() && fresh.now->volumes.empty() && fresh.now->liquid.solver < 0 && fresh.now->deformer.solver < 0) { // nothing for the GPU
        *out = {};
        out->step = std::min(fresh.step, fresh.last);
        return true;
    }
    if (!ensureRenderer()) {
        *error = lastError_;
        return false;
    }
    const bool ok = renderer_->simulate(fresh, *this, pictures.images, out, error);
    trimCaches();
    return ok;
}

SimulationMeshesHandle SceneFrameSource::meshesOf(const SceneRecipe& recipe, std::size_t node, const SceneFootage& footage, QString* error) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ++call_;
    renew();
    std::vector<Frame> used;
    const ScenePictures pictures = picturesOf(recipe, footage, &used);
    SimulationMeshesHandle out;
    if (node < recipe.nodes.size() && recipe.nodes[node].simulation && ensureRenderer()) {
        meshes(*recipe.nodes[node].simulation, pictures.images, true, &out);
    }
    if (!out) {
        const QString why = meshes_.takeError();
        *error = why.isEmpty() ? QObject::tr("The simulation has no liquid and nothing that bends.") : why;
    }
    trimCaches();
    return out;
}

std::shared_ptr<SimulationStates::Saved> SceneFrameSource::takeSimulations() {
    const std::lock_guard<std::mutex> lock(mutex_);
    const std::lock_guard<std::mutex> creating(creating_);
    return renderer_ ? renderer_->takeSimulations() : std::exchange(saved_, nullptr);
}
void SceneFrameSource::adoptSimulations(std::shared_ptr<SimulationStates::Saved> saved) {
    const std::lock_guard<std::mutex> lock(creating_);
    saved_ = std::move(saved);
}

void SceneFrameSource::renew() {
    {
        const std::lock_guard<std::mutex> lock(creating_);
        if (!context_ || !context_->isLost()) {
            return;
        }
        if (renderer_) {
            saved_ = renderer_->takeSimulations();
        }
        renderer_.reset();
        rendererFailed_ = false;
        context_.reset();
    }
    if (paths_) {
        traced_ = paths_->finish();
        paths_.reset();
    }
    if (DriverGuard::instance().last().cause == DriverGuard::Cause::Memory) {
        MemoryTierManager::shared()->noteShortage(); // smaller chunks
    }
    plugins_.reset();
    pictures_.clear();
    cache_.clear();
    colorReady_ = false; // pictureRenderer_ begins anew with it
    overlayDirty_ = true;
    unreadable_.clear();
    lastError_.clear(); // of the lost device
}

bool SceneFrameSource::ensureContext(QString* error) {
    const std::lock_guard<std::mutex> lock(creating_);
    context_ = context_ ? context_ : VulkanContext::shared(error);
    return context_ != nullptr;
}

bool SceneFrameSource::createRenderer(QString* error) {
    if (!ensureContext(error)) {
        return false;
    }
    const std::lock_guard<std::mutex> lock(creating_);
    if (!renderer_ && !rendererFailed_) {
        renderer_ = VulkanSceneRenderer::create(context_, error, queue_);
        rendererFailed_ = !renderer_;
        if (renderer_ && saved_) {
            renderer_->adoptSimulations(std::exchange(saved_, nullptr));
        }
    }
    return renderer_ != nullptr;
}
bool SceneFrameSource::ensureRenderer() {
    QString error;
    if (!createRenderer(&error)) {
        lastError_ = error.isEmpty() ? lastError_ : QObject::tr("3D rendering is unavailable: %1").arg(error);
        missing_ = lastError_;
        return false;
    }
    if (std::exchange(overlayDirty_, false)) {
        renderer_->setOverlay(settings_.overlay);
    }
    return true;
}

// What the slots of `chain` show; scenes and deep graphs among them are rendered.
std::vector<SceneFrameSource::Frame> SceneFrameSource::framesOf(const EffectChain& chain, const std::vector<SceneMedia>& media) {
    static const SceneFootage none;
    const std::vector<EffectMediaRequest>& requests = chain.media();
    std::vector<Frame> frames(requests.size());
    for (std::size_t slot = 0; slot < requests.size() && slot < media.size(); ++slot) {
        frames[slot] = media[slot].frame;
        if (!frames[slot] && requests[slot].isRendered()) {
            frames[slot] = layerOf(requests[slot], media[slot].scene ? *media[slot].scene : none);
        }
    }
    return frames;
}

const SceneFrameSource::Picture* SceneFrameSource::picture(const ScenePictureSource& source,
                                                           const std::vector<SceneMedia>& media) {
    std::vector<Frame> frames = framesOf(*source.chain, media);
    Hasher64 hasher;
    hasher.add(source.identity);
    hasher.add(source.data);
    for (const Frame& frame : frames) {
        addFrame(hasher, frame.get());
    }
    const std::uint64_t identity = hasher.value();
    const auto known = std::find_if(pictures_.begin(), pictures_.end(),
                                    [identity](const Picture& entry) { return entry.identity == identity; });
    if (known != pictures_.end()) {
        known->lastUsed = call_;
        return &*known;
    }
    return render(identity, *source.chain, std::move(frames), source.data);
}

// A new picture; the last of pictures_.
const SceneFrameSource::Picture* SceneFrameSource::render(std::uint64_t identity, const EffectChain& chain, std::vector<Frame> frames, bool data) {
    QString error;
    if (!colorReady_ && !pictureRenderer_->setColor(settings_.color, &error)) {
        lastError_ = QObject::tr("The pictures of the 3D scene cannot be rendered: %1").arg(error);
        return nullptr;
    }
    colorReady_ = true;
    Picture made;
    made.image.image = pictureRenderer_->render(chain, frames, data, settings_.renderSize, &error);
    if (!made.image.image) {
        lastError_ = error;
        return nullptr;
    }
    ++statistics_.pictures;
    made.identity = identity;
    made.image.identity = identity;
    made.image.data = data;
    const QSize size = made.image.image->size();
    made.aspect = static_cast<float>(size.width()) / static_cast<float>(size.height());
    for (const Frame& frame : frames) {
        if (frame) { // the first one gives the raster, and with it the width of its pixels
            made.aspect = static_cast<float>(static_cast<double>(made.aspect) * frame->shape().pixelAspect);
            break;
        }
    }
    made.footage = std::move(frames);
    made.lastUsed = call_;
    pictures_.push_back(std::move(made));
    return &pictures_.back();
}

ScenePictures SceneFrameSource::picturesOf(const SceneRecipe& recipe, const SceneFootage& footage, std::vector<Frame>* used) {
    ScenePictures result;
    if (recipe.pictures.empty() || !pictureRenderer_) {
        return result;
    }
    static const std::vector<SceneMedia> none;
    Hasher64 hasher;
    for (std::size_t row = 0; row < recipe.pictures.size(); ++row) {
        const Picture* made = picture(recipe.pictures[row], row < footage.pictures.size() ? footage.pictures[row] : none);
        result.images.push_back(made ? made->image : ScenePicture{});
        result.aspects.push_back(made ? made->aspect : 0.0F);
        hasher.add(made ? made->identity : std::uint64_t(0));
        if (made) {
            used->insert(used->end(), made->footage.begin(), made->footage.end());
        }
    }
    result.identity = hasher.value();
    return result;
}

// Pictures of this call stay whatever they need, others while there is room.
std::uint64_t SceneFrameSource::cacheRoom(std::uint64_t held) const {
    const std::uint64_t Share = std::uint64_t(8) << DriverGuard::instance().caution();
    return context_ ? std::max(LeastCache, (context_->availableDeviceMemory() + held) / Share) : LeastCache;
}
void SceneFrameSource::trimCaches() {
    cache_.setCapacity(static_cast<std::size_t>(cacheRoom(cache_.bytes())));
    std::uint64_t bytes = 0;
    for (const Picture& entry : pictures_) {
        bytes += entry.image.image->byteSize();
    }
    const std::uint64_t room = cacheRoom(bytes);
    while (bytes > room) {
        const auto oldest = std::min_element(pictures_.begin(), pictures_.end(),
                                             [](const Picture& a, const Picture& b) { return a.lastUsed < b.lastUsed; });
        if (oldest->lastUsed == call_) {
            return;
        }
        bytes -= oldest->image.image->byteSize();
        pictures_.erase(oldest);
    }
}

template <typename Found>
void SceneFrameSource::prepare(const SceneRecipe& recipe, const SceneRecipe* nextRecipe, const SceneFootage& footage,
                               std::vector<Frame>* used, Found found, Shot* shot) {
    shot->pictures = picturesOf(recipe, footage, used);
    SceneEvaluation evaluation = evaluateRecipe(recipe, *assets_, settings_.import);
    if (!evaluation.messages.empty()) {
        lastError_ = QString::fromStdString(evaluation.messages.front());
    }
    SceneEvaluation next;
    if (nextRecipe) {
        next = evaluateRecipe(*nextRecipe, *assets_, settings_.import);
    }
    addFiles(recipe, *evaluation.scene, &shot->pictures);
    // Overscan (lens distortion, SceneRecipe::overscan): more pixels for the
    // wider gate, so the distorted picture keeps its full resolution.
    const float scale = recipe.render.resolutionScale * std::max(1.0F, recipe.overscan);
    Render3DKey& key = shot->key;
    key.recipeHash = recipe.hash;
    key.assetVersion = evaluation.assetVersion;
    key.pictures = shot->pictures.identity;
    if (nextRecipe) {
        Hasher64 hasher;
        hasher.add(nextRecipe->hash);
        hasher.add(next.assetVersion);
        key.next = hasher.value();
    }
    for (const SceneRecipeNode& node : recipe.nodes) { // baked or not looks different
        if (node.simulation && bakes_.find(node.simulation->bake)) {
            Hasher64 hasher(key.assetVersion);
            hasher.add(node.simulation->bake);
            hasher.add(bakes_.revision());
            key.assetVersion = hasher.value();
        }
    }
    // Whoever cannot wait gets the last meshes of a simulation until these are there.
    std::vector<SimulationMeshesHandle> meshed(evaluation.scene->simulations.size());
    for (std::size_t i = 0; picturesReady_ && i < meshed.size(); ++i) {
        if (!meshes(*evaluation.scene->simulations[i].recipe, shot->pictures.images, false, &meshed[i])) {
            Hasher64 hasher(key.assetVersion);
            hasher.add(meshed[i] ? meshed[i]->content : std::uint64_t(1));
            key.assetVersion = hasher.value();
        }
    }
    key.width = std::clamp(static_cast<int>(std::lround(settings_.renderSize.width() * scale)), 1, 16384);
    key.height = std::clamp(static_cast<int>(std::lround(settings_.renderSize.height() * scale)), 1, 16384);
    key.precision = recipe.render.useDefaultPrecision ? settings_.defaultPrecision : recipe.render.precision;
    key.overlays = settings_.overlays;
    if (found(key)) {
        return;
    }
    fitCards(shot->pictures.aspects, &evaluation);
    SceneMoments moments;
    if (next.scene) {
        fitCards(*evaluation.scene, &next);
        moments.next = next.scene.get();
    }
    for (const SceneEvaluation::Lock& lock : evaluation.locks) {
        moments.locks.push_back({lock.frame, lock.scene.get()});
    }
    for (const SceneSimulation& simulation : evaluation.scene->simulations) {
        bodies(*simulation.recipe, shot->pictures.images, true, &moments.bodies.emplace_back());
    }
    for (std::size_t i = 0; !picturesReady_ && i < meshed.size(); ++i) {
        meshes(*evaluation.scene->simulations[i].recipe, shot->pictures.images, true, &meshed[i]);
    }
    if (const QString why = picturesReady_ ? QString() : meshes_.takeError(); !why.isEmpty()) {
        missing_ = lastError_ = why;
    }
    moments.meshes = std::move(meshed);
    buildFrameData(*evaluation.scene, evaluateWorld(*evaluation.scene), recipe.render, settings_.defaultCamera, key.width,
                   key.height, &shot->data, moments);
    const SceneMotion::Shutter shutter = SceneMotion::shutterOf(recipe.render);
    if (!shutter.isOpen() || !moments.next) {
        return;
    }
    if (recipe.render.motionBlur == Render3DOptions::MotionBlur::Velocity && !recipe.render.tracesPaths()) { // paths have moments anyway
        shot->shutter = shutter;
        return;
    }
    if (nextRecipe->hash == recipe.hash && evaluation.scene->simulations.empty()) {
        return; // nothing moves
    }
    shot->moments.resize(static_cast<std::size_t>(recipe.render.motionSamples));
    for (std::size_t i = 0; i < shot->moments.size(); ++i) {
        moments.later = shutter.moment(static_cast<int>(i), recipe.render.motionSamples);
        const Scene3D scene = SceneMotion::sceneAt(*evaluation.scene, *next.scene, moments.later);
        buildFrameData(scene, evaluateWorld(scene), recipe.render, settings_.defaultCamera, key.width, key.height, &shot->moments[i], moments);
    }
}

SceneFrameSource::Frame SceneFrameSource::layerOf(const EffectMediaRequest& request, const SceneFootage& footage) {
    if (request.deep) {
        return deepOf(request, footage, nullptr);
    }
    if (request.plugin) {
        return pluginOf(request, footage);
    }
    if (!request.scene) {
        return nullptr;
    }
    ++statistics_.requests;
    const SceneRecipe& recipe = *request.scene;
    auto rendered = std::make_shared<Rendered>();
    const auto wanted = static_cast<std::size_t>(request.sceneLayer);
    unsigned missing = request.sceneLayers | sceneLayerBit(request.sceneLayer);
    const bool traces = recipe.render.tracesPaths() && request.sceneLayer == SceneLayer::Picture;
    // Whoever wants layers with it asks for the picture by itself.
    missing &= recipe.render.tracesPaths() && !traces ? ~sceneLayerBit(SceneLayer::Picture) : ~0U;
    Shot shot;
    Frame traced;
    prepare(recipe, request.sceneNext.get(), footage, &rendered->footage, [&](const Render3DKey& key) {
        PathTracer::Result known;
        if (traces && paths_ && paths_->find(tracedIdentity(key), &known) && known.frame) {
            traced = known.frame;
            return true;
        }
        if (const std::shared_ptr<const Rendered> cached = cache_.find(key)) {
            rendered->layers = cached->layers;
            for (std::size_t layer = 0; layer < rendered->layers.size(); ++layer) {
                missing &= rendered->layers[layer] ? ~(1U << layer) : ~0U;
            }
        }
        return rendered->layers[wanted] != nullptr;
    }, &shot);
    if (traced || rendered->layers[wanted]) {
        ++statistics_.cacheHits;
        return traced ? traced : rendered->layers[wanted];
    }
    if (traces && tracedOf(request, &shot, &traced)) {
        return traced;
    }
    if (!ensureRenderer()) {
        return nullptr;
    }
    SceneRenderJob job{shot.data};
    job.precision = shot.key.precision;
    job.background = recipe.render.background;
    job.overlays = settings_.overlays;
    job.layers = missing;
    job.pictures = &shot.pictures.images;
    job.simulations = this;
    job.moments = &shot.moments;
    job.shutter = shot.shutter;
    // The layers stay on the GPU: the descriptors carry the device images,
    // viewer and export sample them directly (no readback, no upload).
    SceneLayerImages images;
    QString error;
    if (!renderer_->renderToDevice(job, &images, &error)) {
        missing_ = lastError_ = error;
        return nullptr;
    }
    noteSimulations();
    ++statistics_.renders;
    return keep(shot.key, std::move(rendered), images, wanted);
}

std::uint64_t SceneFrameSource::tracedIdentity(const Render3DKey& key) const {
    Hasher64 hasher(key.hash());
    hasher.add(views_);
    return hasher.value();
}

bool SceneFrameSource::tracedOf(const EffectMediaRequest& request, Shot* shot, Frame* out) {
    if (!ensureContext(&lastError_)) {
        return false;
    }
    if (!paths_) {
        paths_ = std::make_unique<PathTracer>(context_, queue_, pictureRenderer_ ? pictureRenderer_->frameMemory() : nullptr);
        if (traced_) {
            paths_->adopt(std::exchange(traced_, nullptr));
        }
    }
    PathTracer::Job job;
    job.identity = tracedIdentity(shot->key);
    PathTracer::Result result;
    if (paths_->find(job.identity, &result) && !result.error.isEmpty()) {
        missing_ = lastError_ = QObject::tr("Paths cannot be traced, the scene is rasterized: %1").arg(result.error);
        return false;
    }
    if (std::any_of(shot->data.simulations.begin(), shot->data.simulations.end(), [](const SceneSimulationDraw& draw) { return draw.particles || draw.volume; })) {
        if (!ensureRenderer()) {
            return false;
        }
        SceneRenderJob shown{shot->data};
        shown.pictures = &shot->pictures.images;
        shown.simulations = this;
        shown.moments = &shot->moments;
        QString error;
        job.path.matter = renderer_->matter(shown, &error);
        noteSimulations();
        if (!error.isEmpty() && !job.path.matter) {
            missing_ = lastError_ = QObject::tr("Paths cannot be traced, the scene is rasterized: %1").arg(error);
            return false;
        }
    }
    const SceneRecipe& recipe = *request.scene;
    job.node = recipe.nodes.empty() ? 0 : static_cast<std::uint64_t>(recipe.nodes.back().graphNode);
    // Copied: a failure falls back to the rasteriser, which needs them.
    job.path.moments = shot->moments;
    if (job.path.moments.empty()) {
        job.path.moments.push_back(shot->data);
    }
    job.path.pictures = shot->pictures.images;
    job.path.background = recipe.render.background;
    job.path.paths = recipe.render.paths;
    job.path.precision = shot->key.precision;
    ++statistics_.renders;
    result = picturesReady_ ? paths_->start(std::move(job), picturesReady_) : paths_->render(std::move(job));
    if (!result.error.isEmpty()) {
        missing_ = lastError_ = QObject::tr("Paths cannot be traced, the scene is rasterized: %1").arg(result.error);
        return false;
    }
    *out = result.frame;
    return true;
}

SceneFrameSource::Frame SceneFrameSource::keep(const Render3DKey& key, std::shared_ptr<Rendered> rendered, const SceneLayerImages& images,
                                               std::size_t wanted) {
    std::size_t bytes = 0; // device memory
    for (std::size_t layer = 0; layer < images.size(); ++layer) {
        if (images[layer]) {
            rendered->layers[layer] = describe(images[layer]);
        }
        bytes += rendered->layers[layer] ? static_cast<std::size_t>(rendered->layers[layer]->deviceImage->byteSize()) : 0;
    }
    Frame result = rendered->layers[wanted];
    cache_.insert(key, std::move(rendered), bytes);
    return result;
}

// Null if the names say nothing or the same: the samples stay as they are.
std::shared_ptr<const ColorLut3D> SceneFrameSource::conversion(const std::string& from, const std::string& to) {
    if (from.empty() || to.empty()) {
        return nullptr;
    }
    const auto known = std::find_if(conversions_.begin(), conversions_.end(),
                                    [&](const Conversion& entry) { return entry.from == from && entry.to == to; });
    if (known != conversions_.end()) {
        return known->lut;
    }
    const ColorManagement& color = ColorManagement::instance();
    const QString names[] = {QString::fromStdString(from), QString::fromStdString(to)};
    for (const QString& name : names) {
        if (!color.colorSpaces().contains(name)) {
            lastError_ = QObject::tr("Deep Color Correct: the OCIO configuration has no color space \"%1\".").arg(name);
            return nullptr;
        }
    }
    ColorTransformRequest request;
    request.inputColorSpace = names[0];
    request.workingColorSpace = names[1];
    QString error;
    conversions_.push_back({from, to, color.bakePipeline(request, ColorLut3D::DefaultSize, &error).toWorking});
    if (!error.isEmpty()) {
        lastError_ = error;
    }
    return conversions_.back().lut;
}

bool SceneFrameSource::samples(const EffectMediaRequest& request, const SceneFootage& footage, DeepImage* out, QString* error) {
    const std::lock_guard<std::mutex> lock(mutex_);
    ++call_;
    renew();
    lastError_.clear();
    missing_.clear();
    *out = {};
    if (request.deep) {
        deepOf(request, footage, out);
    }
    trimCaches();
    if (!missing_.isEmpty()) {
        *error = missing_;
        return false;
    }
    if (out->isEmpty()) {
        *error = lastError_.isEmpty() ? QObject::tr("There are no deep samples.") : lastError_;
        return false;
    }
    return true;
}

SceneFrameSource::Frame SceneFrameSource::pluginOf(const EffectMediaRequest& request, const SceneFootage& footage) {
    ++statistics_.requests;
    static const std::vector<SceneMedia> none;
    const OfxRecipe& recipe = *request.plugin;
    if (!pictureRenderer_ || !ensureContext(&lastError_)) {
        return nullptr;
    }
    OfxRenderer::Job job;
    job.recipe = request.plugin;
    job.size = settings_.renderSize;
    Hasher64 hasher(recipe.hash);
    hasher.add(job.size.width());
    hasher.add(job.size.height());
    for (std::size_t row = 0; row < recipe.pictures.size(); ++row) {
        const Picture* made = picture(recipe.pictures[row], row < footage.pictures.size() ? footage.pictures[row] : none);
        job.pictures.push_back(made ? made->image.image : nullptr);
        hasher.add(made ? made->identity : std::uint64_t(0));
    }
    job.identity = hasher.value();
    if (!plugins_) {
        plugins_ = std::make_unique<OfxRenderer>(context_, queue_, pictureRenderer_->frameMemory());
    }
    OfxRenderer::Result result;
    if (plugins_->find(job.identity, &result)) {
        ++statistics_.cacheHits;
    } else {
        ++statistics_.renders;
        result = picturesReady_ ? plugins_->start(std::move(job), picturesReady_) : plugins_->render(std::move(job));
    }
    lastError_ = result.error.isEmpty() ? lastError_ : result.error;
    return result.frame;
}

SceneFrameSource::Frame SceneFrameSource::deepOf(const EffectMediaRequest& request, const SceneFootage& footage, DeepImage* samples) {
    ++statistics_.requests;
    static const std::vector<SceneMedia> none;
    static const SceneFootage nothing;
    const DeepRecipe& recipe = *request.deep;
    auto rendered = std::make_shared<Rendered>();
    Hasher64 content;
    const auto mediaOf = [&](std::int32_t row) -> const std::vector<SceneMedia>& {
        return row >= 0 && static_cast<std::size_t>(row) < footage.pictures.size() ? footage.pictures[static_cast<std::size_t>(row)] : none;
    };
    // Everything the graph is made of, and by it the key.
    std::vector<Shot> shots(recipe.nodes.size());
    SceneDeepJob job{recipe};
    job.sources.resize(recipe.nodes.size());
    job.conversions.resize(recipe.nodes.size());
    job.pictures.resize(recipe.pictures.size());
    for (std::size_t node = 0; node < recipe.nodes.size(); ++node) {
        const DeepRecipeNode& step = recipe.nodes[node];
        if (step.op == DeepOp::Scene) {
            const std::vector<SceneMedia>& media = mediaOf(step.sources[0]);
            const EffectMediaRequest& scene = recipe.pictures[static_cast<std::size_t>(step.sources[0])].chain->media().front();
            prepare(*scene.scene, nullptr, !media.empty() && media.front().scene ? *media.front().scene : nothing, &rendered->footage,
                    [](const Render3DKey&) { return false; }, &shots[node]);
            content.add(shots[node].key.hash());
        } else if (step.op == DeepOp::File) {
            const std::vector<SceneMedia>& media = mediaOf(step.sources[0]);
            const Frame file = media.empty() ? nullptr : media.front().frame;
            job.sources[node].file = file ? file->deep : nullptr;
            addFrame(content, file.get());
            content.add(static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(job.sources[node].file.get())));
            rendered->footage.push_back(file);
        } else {
            for (const std::int32_t row : step.sources) {
                const Picture* made = row >= 0 && pictureRenderer_ ? picture(recipe.pictures[static_cast<std::size_t>(row)], mediaOf(row)) : nullptr;
                if (made) {
                    job.pictures[static_cast<std::size_t>(row)] = made->image.image;
                    rendered->footage.insert(rendered->footage.end(), made->footage.begin(), made->footage.end());
                }
                content.add(made ? made->identity : std::uint64_t(0));
            }
        }
        job.conversions[node] = conversion(step.from, step.to);
    }
    Render3DKey key;
    key.recipeHash = recipe.hash;
    key.pictures = content.value();
    key.width = settings_.renderSize.width();
    key.height = settings_.renderSize.height();
    const auto wanted = static_cast<std::size_t>(request.sceneLayer);
    if (const std::shared_ptr<const Rendered> cached = samples ? nullptr : cache_.find(key); cached && cached->layers[wanted]) {
        ++statistics_.cacheHits;
        return cached->layers[wanted];
    }
    if (!ensureRenderer()) {
        return nullptr;
    }
    std::vector<SceneRenderJob> scenes;
    scenes.reserve(shots.size()); // they are pointed at
    for (std::size_t node = 0; node < shots.size(); ++node) {
        if (recipe.nodes[node].op == DeepOp::Scene) {
            SceneRenderJob& scene = scenes.emplace_back(SceneRenderJob{shots[node].data});
            scene.pictures = &shots[node].pictures.images;
            scene.simulations = this;
            const std::int32_t row = recipe.nodes[node].sources[0];
            scene.deepTaps = recipe.pictures[static_cast<std::size_t>(row)].chain->media().front().scene->render.deepTaps;
            job.sources[node].scene = &scene;
        }
    }
    job.layers = samples ? 0U : request.sceneLayers | sceneLayerBit(request.sceneLayer);
    job.samples = job.numbers = samples != nullptr;
    SceneDeepResult result;
    QString error;
    if (!renderer_->composeDeep(job, &result, &error)) {
        lastError_ = error;
        return nullptr;
    }
    noteSimulations();
    ++statistics_.renders;
    if (samples) {
        *samples = std::move(result.samples);
        return nullptr;
    }
    return keep(key, std::move(rendered), result.layers, wanted);
}

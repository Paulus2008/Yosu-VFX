#include "FrameAnalyses.h"

#include "MatteAnalysis.h"
#include "PlateAnalysis.h"

namespace {

std::shared_ptr<const VideoFrameDescriptor> descriptor(const QImage& image) {
    const auto packed = VideoFrameDescriptor::fromImage(image);
    if (!packed) {
        return nullptr;
    }
    auto result = std::make_shared<VideoFrameDescriptor>(*packed);
    result->colorState = VideoFrameDescriptor::ColorState::Working;
    return result;
}

std::size_t cacheBytes() {
    return MemoryTierManager::shared()->canSpill() ? AnalysisSource::SpilledCacheBytes
                                                   : AnalysisSource::DefaultCacheBytes;
}

} // namespace

FrameAnalyses::FrameAnalyses(std::function<void(bool)> ready, std::function<void(bool)> loading)
    : loading_(std::move(loading)), mattes_([this] { return std::make_unique<MatteAnalysis>(loading_); }, ready, cacheBytes()),
      plates_([] { return std::make_unique<PlateAnalysis>(); }, ready, cacheBytes()) {}

FrameAnalyses::~FrameAnalyses() = default;

FrameAnalyses::Picture FrameAnalyses::frame(const AnalysisRequest& request) {
    const AnalysisSource::Picture picture = sourceOf(request.media).frame(request);
    if (picture.state == AnalysisSource::State::Pending && request.media.isMatte()) {
        static const std::shared_ptr<const VideoFrameDescriptor> nothing = [] {
            QImage black(1, 1, QImage::Format_Grayscale8);
            black.fill(0);
            return descriptor(black);
        }();
        return {nothing, picture.state, {}};
    }
    return {descriptor(picture.image), picture.state, picture.error};
}

void FrameAnalyses::prefetch(const std::vector<AnalysisRequest>& requests) {
    std::vector<AnalysisRequest> mattes;
    std::vector<AnalysisRequest> plates;
    for (const AnalysisRequest& request : requests) {
        (request.media.isMatte() ? mattes : plates).push_back(request);
    }
    mattes_.prefetch(std::move(mattes));
    plates_.prefetch(std::move(plates));
}

bool FrameAnalyses::isSettled(const AnalysisRequest& request) const {
    return sourceOf(request.media).isSettled(request);
}

std::shared_ptr<const VideoFrameDescriptor> FrameAnalyses::compute(const AnalysisRequest& request, QString* error) {
    std::unique_ptr<FrameAnalysis>& direct = request.media.isMatte() ? directMattes_ : directPlates_;
    if (!direct) {
        if (request.media.isMatte()) {
            direct = std::make_unique<MatteAnalysis>(loading_);
        } else {
            direct = std::make_unique<PlateAnalysis>();
        }
    }
    return descriptor(direct->run(request, error));
}

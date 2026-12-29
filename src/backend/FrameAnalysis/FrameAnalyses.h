#pragma once

#include "AnalysisSource.h"

// The analyses a host offers to its chains (EffectMediaRequest::isAnalysis):
// AI mattes and temporal clean plates, each with its own worker, so a slow
// network does not hold up a plate. The viewer calls frame(), prefetch() and
// isSettled(), which never wait; the export calls compute().
class FrameAnalyses final {
public:
    // `ready` as in AnalysisSource, from either worker thread. `loading`:
    // the AI engine starts (true) and is up (false), from the thread that
    // computes, before the `ready` of that matte.
    explicit FrameAnalyses(std::function<void(bool wanted)> ready = {},
                           std::function<void(bool loading)> loading = {});
    ~FrameAnalyses();

    struct Picture {
        // For the chain, in the working space. Null: none, the chain goes on
        // without (EffectChain::appendMatte, appendPlate).
        std::shared_ptr<const VideoFrameDescriptor> frame;
        AnalysisSource::State state = AnalysisSource::State::Pending;
        QString error; // State::Failed: why
    };
    // A matte that is still computed with nothing to hold is transparent:
    // the unkeyed picture never shows.
    Picture frame(const AnalysisRequest& request);
    // The frames after the shown one, nearest first.
    void prefetch(const std::vector<AnalysisRequest>& requests);
    bool isSettled(const AnalysisRequest& request) const;

    // The picture now, on the calling thread; null with *error.
    std::shared_ptr<const VideoFrameDescriptor> compute(const AnalysisRequest& request, QString* error);

private:
    AnalysisSource& sourceOf(const EffectMediaRequest& request) noexcept {
        return request.isMatte() ? mattes_ : plates_;
    }
    const AnalysisSource& sourceOf(const EffectMediaRequest& request) const noexcept {
        return request.isMatte() ? mattes_ : plates_;
    }

    const std::function<void(bool)> loading_;
    AnalysisSource mattes_;
    AnalysisSource plates_;
    std::unique_ptr<FrameAnalysis> directMattes_; // compute()
    std::unique_ptr<FrameAnalysis> directPlates_;
};

#pragma once

#include "PacedDevice.h"

// Sends over the network with NDI, 16 bit 4:2:2 (P216). The library of the NDI
// runtime is loaded if the user has installed it; nothing of it is part of the
// program. Without a library there is no device.
class NdiDevice final : public PacedDevice {
public:
    static std::shared_ptr<VideoOutputDevice> installed();
    // From one library file; null if it is none.
    static std::shared_ptr<VideoOutputDevice> from(const QString& library);

    ~NdiDevice() override;
    QString id() const override { return QStringLiteral("ndi"); }
    QString name() const override { return QStringLiteral("NDI: Yosu VFX"); }
    std::vector<OutputFormat> formats() const override { return OutputFormat::common({OutputPacking::Deep422}); }
    bool start(const OutputFormat& format, int channels, Callbacks callbacks, QString* error) override;
    void stop() override;

    struct Library;
    explicit NdiDevice(std::unique_ptr<Library> library);

private:
    void deliver(const Frame& frame) override;

    std::unique_ptr<Library> library_;
    void* sender_ = nullptr;
    OutputFormat format_;
    int channels_ = 2;
    std::vector<float> sound_; // of the sending thread: a channel after the other
};

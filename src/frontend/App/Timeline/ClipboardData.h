#pragma once

#include "ClipSet.h"

#include <QMimeData>

// Copied clips on the clipboard of the system. Within the program they are
// handed over as they are; the text form for another one is made when that asks
// for it, so copying a thousand clips costs nothing.
class ClipboardData final : public QMimeData {
public:
    static constexpr const char* MimeType = "application/x-yosu-timeline-clips";

    explicit ClipboardData(ClipSet clips) : clips_(std::move(clips)) {}

    // Empty: there are no clips. Those of another program have project 0.
    static ClipSet read(const QMimeData* data);
    static bool holdsClips(const QMimeData* data) { return data && data->hasFormat(QLatin1String(MimeType)); }

    bool hasFormat(const QString& mimeType) const override { return mimeType == QLatin1String(MimeType); }
    QStringList formats() const override { return {QLatin1String(MimeType)}; }

protected:
    QVariant retrieveData(const QString& mimeType, QMetaType type) const override;

private:
    ClipSet clips_;
};

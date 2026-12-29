#pragma once

#include "SurfaceControls.h"

#include <QByteArray>
#include <QString>

#include <functional>
#include <vector>

// The language of the Tangent Hub (Ripple, Wave, Element): messages of a length and
// commands, big endian. No connection, no thread.
class TangentProtocol final {
public:
    static constexpr int Port = 64246;

    struct Handlers {
        std::function<void(const SurfaceEvent&)> event;
        std::function<void(int panels)> connected; // the Hub greets: it wants define() and all values
        std::function<void(SurfaceControl)> asked; // the Hub wants to show it
    };

    // Bytes as they arrive, in any pieces. False: this is not a Hub; hang up.
    bool receive(const QByteArray& bytes, const Handlers& handlers);
    void forget() { pending_.clear(); }

    // `folder`: with the files of files().
    static QByteArray define(const QString& application, const QString& folder);
    static QByteArray value(SurfaceControl control, float value);
    static QByteArray mode();

    struct File {
        QString name;
        QByteArray content;
    };
    // The controls of the program and what each panel starts with. The user maps
    // them differently in the Hub.
    static std::vector<File> files();

private:
    QByteArray pending_;
};

#pragma once

#include "SurfaceDevice.h"
#include "TangentProtocol.h"

#include <QTcpSocket>
#include <QTimer>

// Tangent panels by way of the Tangent Hub, a service on this computer the user has
// installed. Looks for it again and again; a Hub that was started later is found.
// GUI thread; the socket does not wait.
class TangentHub final : public SurfaceDevice {
public:
    // `folder`: for the files the Hub reads; made here. `port`: for tests.
    TangentHub(QString folder, EventHandler handler, quint16 port = TangentProtocol::Port);

    QString name() const override { return QStringLiteral("Tangent Hub"); }
    QString status() const override { return status_; }
    void show(const SurfaceState& state) override;

private:
    void lookFor();
    void greet(int panels);
    void send(SurfaceControl control);

    QString folder_;
    EventHandler handler_;
    quint16 port_;
    TangentProtocol protocol_;
    SurfaceState wanted_;
    SurfaceState shown_;
    bool greeted_ = false;
    QString status_;
    QTimer again_;
    QTcpSocket socket_;
};

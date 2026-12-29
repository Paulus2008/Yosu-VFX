#include "TangentHub.h"

#include <QDir>
#include <QSaveFile>

#include <cmath>
#include <initializer_list>

TangentHub::TangentHub(QString folder, EventHandler handler, quint16 port) : folder_(std::move(folder)), handler_(std::move(handler)), port_(port) {
    if (!QDir().mkpath(folder_)) {
        status_ = QStringLiteral("The folder for the Hub cannot be written: %1").arg(folder_);
        return;
    }
    for (const TangentProtocol::File& file : TangentProtocol::files()) {
        QSaveFile target(folder_ + QLatin1Char('/') + file.name);
        if (!target.open(QIODevice::WriteOnly) || target.write(file.content) != file.content.size() || !target.commit()) {
            status_ = QStringLiteral("The folder for the Hub cannot be written: %1").arg(folder_);
            return;
        }
    }
    socket_.setSocketOption(QAbstractSocket::LowDelayOption, 1);
    QObject::connect(&socket_, &QTcpSocket::readyRead, &socket_, [this] {
        TangentProtocol::Handlers handlers;
        handlers.event = handler_;
        handlers.connected = [this](int panels) { greet(panels); };
        handlers.asked = [this](SurfaceControl control) { send(control); };
        if (!protocol_.receive(socket_.readAll(), handlers)) {
            socket_.abort();
        }
    });
    QObject::connect(&socket_, &QTcpSocket::stateChanged, &socket_, [this](QAbstractSocket::SocketState state) {
        if (state == QAbstractSocket::UnconnectedState) {
            greeted_ = false;
            protocol_.forget();
            status_ = QStringLiteral("Waiting for the Tangent Hub on this computer.");
            again_.start();
        }
    });
    again_.setSingleShot(true);
    again_.setInterval(3000);
    QObject::connect(&again_, &QTimer::timeout, &socket_, [this] { lookFor(); });
    status_ = QStringLiteral("Waiting for the Tangent Hub on this computer.");
    lookFor();
}

void TangentHub::lookFor() { socket_.connectToHost(QStringLiteral("127.0.0.1"), port_); }

void TangentHub::greet(int panels) {
    greeted_ = true;
    status_ = QStringLiteral("Connected: %1 panel(s)").arg(panels);
    socket_.write(TangentProtocol::define(QStringLiteral("Yosu VFX"), QDir::toNativeSeparators(folder_)));
    socket_.write(TangentProtocol::mode());
    shown_ = {};
    show(wanted_);
}

void TangentHub::send(SurfaceControl control) {
    const float value = wanted_[control];
    if (greeted_ && !std::isnan(value)) {
        socket_.write(TangentProtocol::value(control, value));
        shown_[control] = value;
    }
}

void TangentHub::show(const SurfaceState& state) {
    wanted_ = state;
    if (!greeted_ || socket_.bytesToWrite() > 1 << 16) {
        return;
    }
    for (std::size_t index = 0; index < indexOf(SurfaceControl::Jog); ++index) {
        const auto control = static_cast<SurfaceControl>(index);
        if (state[control] != shown_[control]) {
            send(control);
        }
    }
}

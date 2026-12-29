#pragma once

#include <QString>
#include <QStringList>

#include <cstdint>
#include <optional>
#include <vector>

// How Cryptomatte names things (Cryptomatte.h): ids of objects, the layers that are made
// of a set, what a node keeps. Needs no file.
namespace Cryptomatte {

// The bits of the float a name gets.
std::uint32_t idOf(const QString& name) noexcept;
QString hexOf(std::uint32_t id);

// The sets the layers of a file make up: "CryptoObject", "CryptoMaterial" ...
QStringList setsOf(const QStringList& layers);

// A layer that is made of a set.
struct Request {
    enum class Kind {
        Matte,   // r = g = b = a = how much of the pixel the ids cover
        Colours, // each object in a colour of its own
        Place    // r, g: the pixel of the file, for the picker; survives any transform
    };
    QString set;
    Kind kind = Kind::Matte;
    std::vector<std::uint32_t> ids; // of a matte, sorted

    static std::optional<Request> parse(const QString& layer);
    QString toLayer() const;
};

// What a Cryptomatte node keeps as its text: the set and the chosen objects.
struct Selection {
    struct Object {
        std::uint32_t id = 0;
        QString name; // empty: unknown

        QString label() const { return name.isEmpty() ? hexOf(id) : name; }
        bool operator==(const Object& o) const { return id == o.id && name == o.name; }
    };
    QString set;
    std::vector<Object> objects;

    static Selection parse(const QString& text);
    QString toString() const;
    // Adds it, or takes it out again.
    void toggle(const Object& object);
    std::vector<std::uint32_t> ids() const;
};

} // namespace Cryptomatte

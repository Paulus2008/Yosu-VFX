#pragma once

#include <QImage>
#include <QJsonObject>
#include <QString>

#include <array>
#include <functional>
#include <memory>

// A .cube file (Adobe / Resolve): a 3D table, or one curve per channel, over a
// box of values. Immutable and shared: a grade, its undo steps and the frames
// in flight hold the same table. The numbers lie in a picture, as the effect kernel
// Lut reads them (Kernels/GradeKernels.h): the slices of blue side by side.
class CubeLut final {
public:
    static constexpr int MaximumPoints = 129;       // per axis of a 3D table
    static constexpr int MaximumCurvePoints = 4096; // longer curves are resampled
    static constexpr int ExportPoints = 33;

    using Handle = std::shared_ptr<const CubeLut>;
    using Rgb = std::array<float, 3>;

    // Null and *error for text that is no complete table.
    static Handle parse(const QByteArray& text, const QString& name, QString* error = nullptr);
    static Handle load(const QString& path, QString* error = nullptr);
    // A 3D table of `points` per axis from a picture made by lattice().
    static Handle fromLattice(const QString& name, int points, const QImage& lattice, const QString& comment = QString());
    // Every point of a table over 0..1 as the pixel of a picture: whatever a
    // renderer does to it is the table of that.
    static QImage lattice(int points);

    bool save(const QString& path, QString* error = nullptr) const;
    QByteArray toText() const;

    const QString& name() const noexcept { return name_; }
    const QString& comment() const noexcept { return comment_; }
    bool isCurves() const noexcept { return points_ == 0; }
    int size() const noexcept { return isCurves() ? table_->width() : points_; }
    int columns() const noexcept { return columns_; }
    const Rgb& low() const noexcept { return low_; }
    const Rgb& high() const noexcept { return high_; }
    const std::shared_ptr<const QImage>& table() const noexcept { return table_; }
    // Names the content: equal tables have the same.
    const QString& identity() const noexcept { return identity_; }

    // With the numbers: a project does not depend on the file.
    QJsonObject toJson() const;
    static Handle fromJson(const QJsonObject& object);

private:
    CubeLut() = default;
    static Handle finished(CubeLut lut);
    Rgb entry(int index) const; // in the order of the file

    QString name_;
    QString comment_;
    int points_ = 0; // 0 = curves
    int columns_ = 1;
    Rgb low_{0.0F, 0.0F, 0.0F};
    Rgb high_{1.0F, 1.0F, 1.0F};
    std::shared_ptr<const QImage> table_;
    QString identity_;
    QString packed_; // the numbers as they are saved, made once
};

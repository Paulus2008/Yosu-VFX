#pragma once

#include "MediaAddress.h"

#include <QString>
#include <QStringList>

#include <optional>
#include <vector>

// The numbered files of one shot. Its pattern is `shot.%04d.exr`; also read
// are `shot.####.exr`, and `<UDIM>` for texture tiles, whose numbers (1001 ..)
// count like frames. Files are found once, in find(): the list of numbers
// then answers every question without the disk.
class ImageSequence final {
public:
    // The sequence `path` names: a pattern, or a file with a number that has
    // neighbours. Empty if there is none. Reads the directory.
    static ImageSequence find(const QString& path);
    // One picture as a sequence with the number 0.
    static ImageSequence single(const QString& path);
    // Names for files to come, without numbers(): of a pattern, of a file
    // with a number of three digits or more, else `shot.exr` becomes
    // `shot.%04d.exr`. Does not look at the disk.
    static ImageSequence toWrite(const QString& path);
    // `path` contains a pattern; does not look at the disk.
    static bool isPattern(const QString& path);
    // The file, or a file of the sequence, that `address` names is there.
    static bool isOnDisk(const QString& address);
    // For an import: the files of a sequence become one pattern, every other
    // path stays. The order is that of the first file of each.
    static QStringList grouped(const QStringList& paths);

    // A file format of picture sequences (EXR, DPX, TIFF, PNG ...).
    static bool handles(const QString& path);

    bool isEmpty() const noexcept { return numbers_.empty(); }
    QString pattern() const; // %04d or <UDIM>
    QString fileOf(int number) const;
    int first() const noexcept { return numbers_.empty() ? 0 : numbers_.front(); }
    int last() const noexcept { return numbers_.empty() ? -1 : numbers_.back(); }
    // Numbers with a file, ascending.
    const std::vector<int>& numbers() const noexcept { return numbers_; }
    bool contains(int number) const;
    // The nearest one before `number` with a file, else the first one: what
    // MediaAddress::Missing::Hold shows.
    int held(int number) const;
    // Without a file between first and last.
    int gaps() const noexcept { return isEmpty() ? 0 : last() - first() + 1 - static_cast<int>(numbers_.size()); }

private:
    struct Parts;
    static std::optional<Parts> split(const QString& path);
    static ImageSequence of(const Parts& parts);

    QString before_; // path up to the number
    QString after_;
    int digits_ = 0; // leading zeros up to here; 0 = a single picture
    bool tiles_ = false;
    std::vector<int> numbers_;
};

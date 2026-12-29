#pragma once

#include <QByteArray>
#include <QString>

#include <optional>
#include <vector>

// Microsoft's compound file (structured storage): folders and files within one
// file. AAF is stored in it. In memory as a tree; the data of a parsed file
// points into its bytes where they lie in one piece.
namespace CompoundFile {

struct Entry {
    QString name;
    bool folder = false;
    QByteArray classId; // 16 bytes, of folders; empty: none
    QByteArray data;    // of files
    std::vector<Entry> children;

    const Entry* find(const QString& child) const noexcept;
    Entry* find(const QString& child) noexcept;
};

// The root; `bytes` must outlive it. Nothing if the file is damaged.
std::optional<Entry> parse(const QByteArray& bytes);
// With sectors of 4 KB; `headerId`: 16 bytes, what kind of file it is.
QByteArray serialize(const Entry& root, const QByteArray& headerId);

} // namespace CompoundFile

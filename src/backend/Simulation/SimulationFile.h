#pragma once

#include "SimulationFrame.h"

#include <QByteArray>
#include <QIODevice>
#include <QString>

#include <memory>

// One moment of a simulation in a file (.yosusim): a header, a table, then parts that
// are packed without loss (zstd) and checked each by itself, so a frame of any size is
// written and read chunk by chunk.
//
//   header | systems | volumes | table of the parts | liquid | volume 0 | ... | particles 0 | particles 1 | ...
namespace SimulationFile {

inline constexpr std::uint32_t Version = 5;
// More particles than this stay in the file; they are read as they are needed.
inline constexpr std::int64_t MostInMemory = std::int64_t(8) << ParticleChunk::Shift;

// `file`: open, able to seek. With ParticlePages it holds one chunk in memory at a time.
bool write(QIODevice& file, const SimulationFrame& frame, QString* error);
// `whole`: all in memory, however much it is.
std::shared_ptr<SimulationFrame> read(const QString& path, bool whole, QString* error);

QByteArray pack(const SimulationFrame& frame);
bool unpack(const QByteArray& file, SimulationFrame* frame, QString* error);

// A share of the particles, evenly drawn, each of which stands for as many more: what a
// frame too large for the viewer shows there. `frame` itself if it has no more than `most`.
std::shared_ptr<const SimulationFrame> thinned(const std::shared_ptr<const SimulationFrame>& frame, std::int64_t most, QString* error);

} // namespace SimulationFile

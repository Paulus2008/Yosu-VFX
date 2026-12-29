#pragma once

#include "CryptomatteNames.h"
#include "ExrFile.h"

#include <string>

// Cryptomatte (Psyop, version 1.2): an EXR holds, per pixel, which objects it shows
// and how much of it each covers, as ranks of (id, coverage) in the layers
// "CryptoObject00", "CryptoObject01" ... The id is the MurmurHash3 of the name, its
// bits taken as a float.
//
// An id must never be filtered. So a matte is made of the ranks while the file is
// read, at its full size, and goes on as a picture: as a layer of the file that is
// made up ("CryptoObject?matte=1a2b3c4d,..."), through the decoder, its caches and
// the export like any other.
namespace Cryptomatte {

// The layers of the ranks of `set`, first rank first; empty: the file has none.
std::vector<const ExrLayer*> ranksOf(const ExrInfo& info, const std::string& set);
// `rgba`: width * 4 floats a row, over info.raster().
bool read(const std::string& path, const ExrInfo& info, const Request& request, float* rgba, std::string* error);
// The object that covers most of a pixel; nothing where there is none.
std::optional<std::uint32_t> idAt(const std::string& path, const ExrInfo& info, const std::string& set, int x, int y, std::string* error);

// Name of an id by the manifest of the file; empty: it does not say.
QString nameOf(const std::string& path, const QString& set, std::uint32_t id);

} // namespace Cryptomatte

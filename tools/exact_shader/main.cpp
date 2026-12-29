// Marks all arithmetic of a SPIR-V module as NoContraction, in place:
//   exact_shader <module.spv>
// Without it a driver may fuse a * b + c into one rounding, and does so anew whenever it
// optimises a pipeline again: the same simulation would give other bits after a while.
// `precise` in the source does not reach into functions.

#include <cstdint>
#include <cstdio>
#include <set>
#include <vector>

namespace {
constexpr std::uint32_t Magic = 0x07230203U;
constexpr std::uint32_t Header = 5;
constexpr std::uint32_t Decorate = 71;
constexpr std::uint32_t MemberDecorate = 72;
constexpr std::uint32_t NoContraction = 42;

bool isArithmetic(std::uint32_t op) { // OpFNegate ... OpFMod, products of vectors and matrices
    switch (op) {
    case 127: case 129: case 131: case 133: case 136: case 140: case 141:
    case 142: case 143: case 144: case 145: case 146: case 147: case 148:
        return true;
    default:
        return false;
    }
}
} // namespace

int main(int argc, char* argv[]) {
    std::FILE* file = argc == 2 ? std::fopen(argv[1], "rb") : nullptr;
    if (!file) {
        std::fprintf(stderr, "usage: exact_shader <module.spv>\n");
        return 2;
    }
    std::vector<std::uint32_t> words;
    std::uint32_t word = 0;
    while (std::fread(&word, sizeof(word), 1, file) == 1) words.push_back(word);
    std::fclose(file);
    std::set<std::uint32_t> marked;
    std::vector<std::uint32_t> added;
    std::size_t last = 0; // behind the decorations
    bool valid = words.size() > Header && words[0] == Magic;
    for (int pass = 0; pass < 2 && valid; ++pass) {
        for (std::size_t at = Header; at < words.size() && valid;) {
            const std::uint32_t op = words[at] & 0xFFFFU;
            const std::uint32_t count = words[at] >> 16U;
            valid = count > 0 && at + count <= words.size();
            if (!valid) break;
            if (pass == 0 && (op == Decorate || op == MemberDecorate)) {
                last = at + count;
                if (op == Decorate && count == 3 && words[at + 2] == NoContraction) marked.insert(words[at + 1]);
            }
            if (pass == 1 && isArithmetic(op) && marked.insert(words[at + 2]).second) {
                added.insert(added.end(), {(3U << 16U) | Decorate, words[at + 2], NoContraction});
            }
            at += count;
        }
    }
    if (!valid || last == 0) {
        std::fprintf(stderr, "%s is no SPIR-V module with decorations\n", argv[1]);
        return 1;
    }
    words.insert(words.begin() + static_cast<std::ptrdiff_t>(last), added.begin(), added.end());
    file = std::fopen(argv[1], "wb");
    const bool written = file && std::fwrite(words.data(), sizeof(word), words.size(), file) == words.size();
    return file && std::fclose(file) == 0 && written ? 0 : 1;
}

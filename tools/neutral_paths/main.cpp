// Takes the name of the person who builds out of the files that are delivered:
//   neutral_paths <folder>
// The own code is compiled without them (cmake/FXSymbols.cmake). Libraries of
// others, already built, write the paths of their sources into programs, and
// below the home folder those hold the name of the user. In every .exe, .dll,
// .dylib and .pdb of the folder it is replaced by one of the same length, so
// that nothing else in the file moves. Runs before a package is signed.
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <string>

namespace {

std::string userName() {
    for (const char* variable : {"USERPROFILE", "HOME"}) {
        if (const char* home = std::getenv(variable); home && *home) {
            return std::filesystem::path(home).filename().string();
        }
    }
    return {};
}

bool isDelivered(const std::filesystem::path& file) {
    const std::string kind = file.extension().string();
    return kind == ".exe" || kind == ".dll" || kind == ".dylib" || kind == ".pdb";
}

bool isSeparator(char c) { return c == '/' || c == '\\'; }

// The places of "Users/<name>/" and "home/<name>/", with either separator, once or doubled.
int replaceIn(std::string& bytes, const std::string& name, const std::string& neutral) {
    int count = 0;
    for (std::size_t at = bytes.find(name); at != std::string::npos; at = bytes.find(name, at + name.size())) {
        const std::size_t end = at + name.size();
        std::size_t before = at;
        while (before > 0 && at - before < 2 && isSeparator(bytes[before - 1])) {
            --before;
        }
        const auto follows = [&](const std::string& folder) { return before >= folder.size() && bytes.compare(before - folder.size(), folder.size(), folder) == 0; };
        if (before < at && end < bytes.size() && isSeparator(bytes[end]) && (follows("Users") || follows("users") || follows("home"))) {
            bytes.replace(at, name.size(), neutral);
            ++count;
        }
    }
    return count;
}

} // namespace

int main(int argc, char* argv[]) {
    const std::string name = userName();
    if (argc != 2 || name.empty()) {
        std::cerr << "neutral_paths <folder>\n";
        return 2;
    }
    std::string neutral = "builder";
    neutral.resize(name.size(), '_');
    for (const auto& entry : std::filesystem::recursive_directory_iterator(argv[1])) {
        if (!entry.is_regular_file() || !isDelivered(entry.path())) {
            continue;
        }
        std::ifstream in(entry.path(), std::ios::binary);
        std::string bytes((std::istreambuf_iterator<char>(in)), {});
        in.close();
        if (const int count = replaceIn(bytes, name, neutral)) {
            std::ofstream out(entry.path(), std::ios::binary | std::ios::trunc);
            if (!out.write(bytes.data(), static_cast<std::streamsize>(bytes.size())).flush()) {
                std::cerr << "Cannot write " << entry.path().string() << '\n';
                return 1;
            }
            std::cout << entry.path().filename().string() << ": " << count << " paths made neutral\n";
        }
    }
    return 0;
}

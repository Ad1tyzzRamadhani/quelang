#include <iostream>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_set>
#include <regex>
#include <filesystem>
#include <stdexcept>

namespace fs = std::filesystem;
inline std::vector<std::string> discoveredObjectFiles;

inline bool hassEnding(const std::string& fullString, const std::string& ending) {
    if (fullString.length() < ending.length()) {
        return false;
    }
    return fullString.compare(fullString.length() - ending.length(), ending.length(), ending) == 0;
}


std::string readFile(const fs::path& path) {
    std::ifstream file(path);
    if (!file) {
        throw std::runtime_error("Cannot open file: " + path.string());
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

void writeFile(const fs::path& path, const std::string& content) {
    std::ofstream file(path);
    if (!file) {
        throw std::runtime_error("Cannot write file: " + path.string());
    }
    file << content;
}

std::string loadLibPath(const fs::path& configPath = "config.crof") {
    static std::string cachedLibPath;
    static bool loaded = false;

    if (loaded) return cachedLibPath;
    loaded = true;

    if (!fs::exists(configPath)) return "";

    std::string content = readFile(configPath);
    std::regex libRegex(R"REGEX(libpath\s*=\s*"([^"]+)")REGEX");
    std::smatch match;

    if (std::regex_search(content, match, libRegex)) {
        cachedLibPath = match[1].str();
        if (!cachedLibPath.empty() && cachedLibPath.back() != '/')
            cachedLibPath += '/';
    }
    return cachedLibPath;
}

std::string processFile(
    const fs::path& filePath,
    std::unordered_set<std::string>& loadedFiles
) {
    fs::path absPath = fs::absolute(filePath);

    if (!loadedFiles.insert(absPath.string()).second) {
        return "";
    }

    std::string content = readFile(absPath);
    std::istringstream input(content);
    std::string line;
    std::string result;
    std::string code;

    static const std::regex importStarRegex(R"(import\*\s+(?:["']([^"']+)["']|([a-zA-Z_][a-zA-Z0-9_]*)))");
    static const std::regex loadQuoted(R"(import\s+["']([^"']+)["'])");
    static const std::regex loadBracket(R"(import\s+(?:\[)?([a-zA-Z_][a-zA-Z0-9_]*)\]?)");

    while (std::getline(input, line)) {
        std::smatch match;
        fs::path depPath;

        if (std::regex_search(line, match, importStarRegex)) {
            std::string target = match[1].matched ? match[1].str() : match[2].str();
            std::string libPath = loadLibPath();

            fs::path objPath;
            if (target.find('/') != std::string::npos || target.find('\\') != std::string::npos || hassEnding(target, ".o")) {
                objPath = target;
            } else {
                if (libPath.empty()) {
                    throw std::runtime_error("libpath not found in config.crof for import* " + target);
                }
                objPath = fs::path(libPath) / (target + ".o");
            }

            if (!fs::exists(objPath)) {
                throw std::runtime_error("Object file not found for import*: " + objPath.string());
            }

            // Masukkan ke daftar file .o yang otomatis harus di-link
            discoveredObjectFiles.push_back(fs::absolute(objPath).string());
            continue; // Jangan masukkan baris import* ke kode sumber AST
        }
        else if (std::regex_search(line, match, loadQuoted)) {
            depPath = match[1].str();
        }
        else if (std::regex_search(line, match, loadBracket)) {
            std::string libPath = loadLibPath();
            if (libPath.empty()) {
                throw std::runtime_error(
                    "libpath not found for import " + match[1].str()
                );
            }
            depPath = fs::path(libPath) / (match[1].str() + ".q");
        }
        else {
            code += line + "\n";
            continue;
        }

        fs::path resolved = absPath.parent_path() / depPath;
        result += processFile(resolved, loadedFiles);
    }

    result += "@line " + absPath.string() + "\n";
    result += code;
    return result;
}

std::string preprocess(const fs::path& entryFile, std::vector<std::string>& outObjFiles) {
    discoveredObjectFiles.clear();
    std::unordered_set<std::string> loadedFiles;
    std::string res = processFile(entryFile, loadedFiles);
    outObjFiles = discoveredObjectFiles;
    return res;
}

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
bool is_use_global_env = false;

inline bool hassEnding(const std::string& fullString, const std::string& ending) {
    if (fullString.length() < ending.length()) {
        return false;
    }
    return fullString.compare(fullString.length() - ending.length(), ending.length(), ending) == 0;
}

std::string normalizeDirSlash(std::string path) {
    if (!path.empty() && path.back() != '/' && path.back() != '\\') {
        path += '/';
    }
    return path;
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

std::string shellsQuote(const std::string& s) {
    std::string quoted = "'";
    for (char c : s) {
        if (c == '\'') {
            quoted += "'\\''";
        } else {
            quoted += c;
        }
    }
    quoted += "'";
    return quoted;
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
    static bool globalLoaded = false;
    static bool cachedForGlobalEnv = false;
    static std::string cachedGlobalPath;

    if (is_use_global_env) {
        if (globalLoaded && cachedForGlobalEnv) {
            return cachedGlobalPath;
        }
        const char* envPath = std::getenv("Q_LIB_PATH");
        if (envPath != nullptr && *envPath != '\0') {
            cachedGlobalPath = normalizeDirSlash(envPath);
            cachedForGlobalEnv = true;
            globalLoaded = true;
            return cachedGlobalPath;
        }
        throw std::runtime_error("Q_LIB_PATH environment variable is not set or empty while is_use_global_env is true.");
    }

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
    std::string target_arch = "arm64";
    static int c;
    if(c == 0) {
        content = " import(asm) qrt/" + target_arch + "/rt0 \n" + content;
        content = " import(asm) qrt/" + target_arch + "/system \n" + content;
        c = 1;
    }
    std::istringstream input(content);
    std::string line;
    std::string result;
    std::string code;
    

    /* Regex untuk import* (.o langsung)
    static const std::regex importStarRegex(R"(import\*\s+(?:["']([^"']+)["']|([a-zA-Z_][a-zA-Z0-9_]*)))");
    
     Regex baru untuk import(asm) (.s assembly)
    static const std::regex importAsmRegex(R"(import\(asm\)\s+(?:["']([^"']+)["']|([a-zA-Z_][a-zA-Z0-9_]*)))");
    static const std::regex loadQuoted(R"(import\s+["']([^"']+)["'])");
    static const std::regex loadBracket(R"(import\s+(?:\[)?([a-zA-Z_][a-zA-Z0-9_]*)\]?)");
    */

    static const std::regex importStarRegex(R"(import\*\s+(?:["']([^"']+)["']|([a-zA-Z0-9_/]*)))");

// Regex baru untuk import(asm) (.s assembly)
static const std::regex importAsmRegex(R"(import\(asm\)\s+(?:["']([^"']+)["']|([a-zA-Z0-9_/]*)))");

static const std::regex loadQuoted(R"(import\s+["']([^"']+)["'])");
static const std::regex loadBracket(R"(import\s+(?:\[)?([a-zA-Z0-9_/]*)\]?)");

    while (std::getline(input, line)) {
        std::smatch match;
        fs::path depPath;

        if (std::regex_search(line, match, importAsmRegex)) {
            std::string target = match[1].matched ? match[1].str() : match[2].str();
            std::string libPath = loadLibPath();

            fs::path asmPath;
            fs::path withExt = hassEnding(target, ".s") ? fs::path(target) : fs::path(target + ".s");

            if (target.find('/') != std::string::npos || target.find('\\') != std::string::npos || hassEnding(target, ".s")) {
                if (fs::exists(withExt)) {
                    asmPath = withExt;
                } else if (!libPath.empty()) {
                    asmPath = fs::path(libPath) / withExt;
                } else {
                    asmPath = withExt;
                }
            } else {
                if (libPath.empty()) {
                    throw std::runtime_error("libpath not found in config.crof for import(asm) " + target);
                }
                asmPath = fs::path(libPath) / withExt;
            }


            if (!fs::exists(asmPath)) {
                throw std::runtime_error("Assembly source file not found for import(asm): " + asmPath.string());
            }

            // Tentukan jalur file .o hasil keluaran kompilasi assembly
            fs::path objPath = asmPath;
            objPath.replace_extension(".o");

            // Jalankan assembler sistem secara otomatis (coba 'as' dulu, jika gagal fallback ke 'gcc -c')
            std::string assembleCmd = "as " + shellsQuote(asmPath.string()) + " -o " + shellsQuote(objPath.string());
            int status = std::system(assembleCmd.c_str());
            if (status != 0) {
                assembleCmd = "gcc -c " + shellsQuote(asmPath.string()) + " -o " + shellsQuote(objPath.string());
                status = std::system(assembleCmd.c_str());
                if (status != 0) {
                    throw std::runtime_error("Failed to assemble " + asmPath.string() + " into object file.");
                }
            }

            // Masukkan file .o yang baru saja dibuat ke daftar otomatis untuk di-link
            discoveredObjectFiles.push_back(fs::absolute(objPath).string());
            
            // Tambahkan juga ke TempFileCleaner jika ingin file .o hasil rakitan asm ini ikut dibersihkan saat bukan mode debug
            // (Opsional, tergantung apakah kamu ingin file .o di libpath dipertahankan atau dihapus)
            continue; // Jangan cetak baris import(asm) ke IR .cro
        }
        else if (std::regex_search(line, match, importStarRegex)) {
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

            discoveredObjectFiles.push_back(fs::absolute(objPath).string());
            continue;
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
            std::string target = match[1].str();
            fs::path basePath = fs::path(libPath) / target;
            fs::path entryCandidate = basePath / "__entry.q";
            
            if (fs::exists(entryCandidate) && fs::is_regular_file(entryCandidate)) {
                depPath = entryCandidate;
            } else {
                depPath = fs::path(libPath) / (target + ".q");
            }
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

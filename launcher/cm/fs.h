// Files for the Content Manager: UTF-8 strings everywhere (fs::path from a std::string is the ANSI code page on
// Windows), forward slashes in pack-relative paths.
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace cm {
namespace fs = std::filesystem;
inline fs::path P(const std::string& s) { return fs::path(std::u8string(s.begin(), s.end())); }
inline std::string U(const fs::path& p) {
    const std::u8string u = p.generic_u8string();
    return std::string(u.begin(), u.end());
}
std::string join(const std::string& a, const std::string& b);   // a/b
std::string file_name(const std::string& p);                    // the last part
std::string stem(const std::string& p);                         // the last part without its extension
std::string parent(const std::string& p);
std::string with_ext(const std::string& p, const std::string& ext);   // ".dds"
std::string lower(std::string s);
bool exists(const std::string& p);
bool is_dir(const std::string& p);
int64_t mtime(const std::string& p);   // 0 when missing
// The same for the pages, which ask about every file they show at every frame (a car with many pictures: hundreds of
// questions, each one a trip to the disk): what was last seen of the file. A worker thread looks again every second at
// the files asked about lately
int64_t seen(const std::string& p);    // 0 when missing
void unsee(const std::string& p);      // written just now: seen() looks at the disk
std::vector<std::string> list_dirs(const std::string& p);    // sorted names, not hidden ones
std::vector<std::string> list_files(const std::string& p);   // sorted names
bool copy_file(const std::string& from, const std::string& to, std::string* err = nullptr);
bool remove_file(const std::string& p);
void open_in_shell(const std::string& p);   // Explorer / the desktop's file manager
}  // namespace cm

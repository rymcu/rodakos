#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "card.h"
#include "sim_board.h"
#include "phone_os/phone_services.h"
#include "rodakos_adapters/file_service.h"
#include "samples.h"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <map>
#include <set>

namespace {
using Bytes = std::vector<uint8_t>;
std::string Path(std::string path) {
    if (path.starts_with("/sdcard/") || path == "/sdcard") path.erase(0, 7);
    if (path.empty() || path.front() != '/') path.insert(0, "/");
    while (path.size() > 1 && path.back() == '/') path.pop_back();
    return path;
}

class MemoryCard final : public rodakos::FileService {
public:
    bool Init() override { return true; }
    void Deinit() override {}
    bool IsMounted() const override { return true; }
    const char* GetMountPoint() const override { return "/sdcard"; }
    FileSystemType GetFileSystemType() const override { return FileSystemType::FATFS; }
    MediumType GetMediumType() const override { return MediumType::SDCard; }
    bool GetCapacity(Capacity& out) override {
        out = {.total_bytes = 16ULL << 30};
        for (const auto& [path, file] : files_) out.used_bytes += file.size();
        out.free_bytes = out.total_bytes - out.used_bytes;
        return true;
    }

    bool ListDirectory(const std::string& path, std::vector<rodakos::FileEntry>& entries) override {
        entries.clear();
        auto prefix = Path(path);
        if (!dirs_.contains(prefix)) { errno = ENOENT; return false; }
        if (prefix != "/") prefix += '/';
        const auto add = [&](const std::string& key, bool dir, size_t bytes) {
            if (!key.starts_with(prefix) || key.size() == prefix.size()) return;
            const auto name = key.substr(prefix.size());
            if (name.find('/') == std::string::npos) {
                entries.push_back({name, "/sdcard" + key, dir, bytes, modified_[key]});
            }
        };
        for (const auto& dir : dirs_) add(dir, true, 0);
        for (const auto& [key, data] : files_) add(key, false, data.size());
        return true;
    }

    bool ReadFile(const std::string& path, Bytes& data) override {
        if (auto* bytes = Find(path)) { data = *bytes; return true; }
        return false;
    }
    bool WriteFile(const std::string& path, const Bytes& data, bool append = false) override {
        const auto key = Path(path);
        if (key == "/" || dirs_.contains(key)) { errno = EISDIR; return false; }
        if (files_.size() >= 128 && !files_.contains(key)) { errno = ENOSPC; return false; }
        EnsureParents(key);
        auto& bytes = files_[key];
        if (append) bytes.insert(bytes.end(), data.begin(), data.end());
        else bytes = data;
        modified_[key] = static_cast<uint64_t>(std::time(nullptr));
        return true;
    }
    bool WriteNewFile(const std::string& path, const Bytes& data) override {
        if (files_.contains(Path(path))) { errno = EEXIST; return false; }
        return WriteFile(path, data);
    }
    bool DeleteFile(const std::string& path) override {
        modified_.erase(Path(path));
        return files_.erase(Path(path)) > 0;
    }
    bool DeleteDirectory(const std::string& path) override {
        const auto key = Path(path);
        if (key == "/" || !dirs_.erase(key)) return false;
        const auto child = key + "/";
        std::erase_if(files_, [&](const auto& file) { return file.first.starts_with(child); });
        std::erase_if(modified_, [&](const auto& item) { return item.first.starts_with(child); });
        std::erase_if(dirs_, [&](const auto& dir) { return dir.starts_with(child); });
        return true;
    }
    bool CreateDirectory(const std::string& path) override {
        const auto key = Path(path);
        if (files_.contains(key)) { errno = EEXIST; return false; }
        EnsureParents(key);
        dirs_.insert(key);
        return true;
    }
    bool Rename(const std::string& src, const std::string& dest) override {
        const auto* file = Find(src);
        return file && WriteNewFile(dest, *file) && DeleteFile(src);
    }
    bool Exists(const std::string& path) override {
        const auto key = Path(path);
        return files_.contains(key) || dirs_.contains(key);
    }
    size_t GetFileSize(const std::string& path) override {
        auto* data = Find(path);
        return data ? data->size() : 0;
    }
    Bytes* Find(const std::string& path) {
        auto it = files_.find(Path(path));
        if (it == files_.end()) { errno = ENOENT; return nullptr; }
        return &it->second;
    }
private:
    void EnsureParents(const std::string& key) {
        for (size_t pos = key.find('/', 1); pos != std::string::npos; pos = key.find('/', pos + 1)) {
            dirs_.insert(key.substr(0, pos));
        }
    }
    std::set<std::string> dirs_{"/", "/Photos", "/Music", "/Recordings"};
    std::map<std::string, Bytes> files_;
    std::map<std::string, uint64_t> modified_;
};
MemoryCard card;
}  // namespace

// Only ImageLibrary's stdio reader is redirected. No file path from the browser reaches the host.
extern "C" FILE* sim_fopen(const char* path, const char* mode) {
    if (!path || !mode || mode[0] != 'r') return nullptr;
    auto* bytes = card.Find(path);
    if (!bytes) return nullptr;
    if (bytes->empty()) {
        // musl's fmemopen rejects size == 0 with EINVAL; provide a zero-length read-only stream.
        static constexpr cookie_io_functions_t kEmptyIo = {
            .read = [](void*, char*, size_t) -> ssize_t { return 0; },
            .write = nullptr,
            .seek = [](void*, off64_t* offset, int whence) -> int {
                if (!offset || (whence != SEEK_SET && whence != SEEK_CUR && whence != SEEK_END)) {
                    return -1;
                }
                if (*offset < 0) return -1;
                return 0;
            },
            .close = [](void*) -> int { return 0; },
        };
        return fopencookie(nullptr, "rb", kEmptyIo);
    }
    return fmemopen(bytes->data(), bytes->size(), "rb");
}

namespace simulator {
std::span<const uint8_t> SamplePhoto(unsigned index) {
    static const std::span<const uint8_t> photos[] = {front, assembly, rear};
    return photos[index % std::size(photos)];
}
void MountStorage(PhoneServices& services) {
    services.SetFileService(&card);
    // Seed only the first boot. Remounting must not restore deleted files.
    static bool seeded = false;
    if (seeded) return;
    seeded = true;
    for (int i = 0; i < 3; ++i) {
        const auto image = SamplePhoto(i);
        card.WriteFile("/Photos/V6-0" + std::to_string(i + 1) + ".jpg", {image.begin(), image.end()});
    }
    for (auto name : {"Demo 01.wav", "Demo 02.wav", "Demo 03.wav"}) {
        card.WriteFile(std::string("/Music/") + name, {});
    }
}
}  // namespace simulator

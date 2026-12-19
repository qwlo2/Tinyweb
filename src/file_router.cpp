#include "file_router.h"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fcntl.h>
#include <unistd.h>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kObjectPrefix = "data/object/";
constexpr std::size_t kHashLength = 64;

bool IsHash(std::string_view hash) {
    return hash.size() == kHashLength && std::all_of(hash.begin(), hash.end(), [](char c) {
        return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
    });
}

}  // namespace

const FileRouter& FileRouter::Instance() {
    static const FileRouter router;
    return router;
}

FileRouter::FileRouter() {
    const char* env_root = std::getenv("TINYWEB_ROOT");
    const bool has_override = env_root && *env_root;
    const std::string source = has_override ? "TINYWEB_ROOT" : "TINYWEB_PROJECT_ROOT";
    const fs::path configured = has_override ? env_root : TINYWEB_PROJECT_ROOT;
    if (!configured.is_absolute()) {
        throw std::runtime_error(source + " requires an absolute path: " + configured.string());
    }

    std::error_code error;
    root_ = fs::canonical(configured, error);
    if (error) {
        throw fs::filesystem_error(source + " cannot resolve project root", configured, error);
    }
    if (!fs::is_directory(root_)) {
        throw std::runtime_error(source + " project root is not a directory: " + root_.string());
    }

    resources_ = root_ / "resources";
    if (!fs::is_directory(resources_)) {
        throw std::runtime_error("resources directory is missing or invalid: " + resources_.string());
    }

    temp_dir_ = root_ / "data/tmp";
    object_dir_ = root_ / "data/object";
    log_dir_ = root_ / "log";
    fs::create_directories(temp_dir_);
    fs::create_directories(object_dir_);

    // 一次性持久化一级分片，上传时只需按需创建二级目录。
    constexpr std::string_view hex = "0123456789abcdef";
    for (char high : hex) {
        for (char low : hex) {
            fs::create_directory(object_dir_ / std::string{high, low});
        }
    }
    if (!SyncDirectory(object_dir_)) {
        throw fs::filesystem_error("cannot sync object directory", object_dir_,
                                   std::error_code(errno, std::generic_category()));
    }
}

bool FileRouter::SyncDirectory(const std::filesystem::path& directory) {
    const int dir_fd = ::open(
        directory.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dir_fd == -1) {
        return false;
    }

    int sync_result;
    do {
        sync_result = ::fsync(dir_fd);
    } while (sync_result == -1 && errno == EINTR);
    const int sync_errno = errno;

    const int close_result = ::close(dir_fd);
    if (sync_result == -1) {
        errno = sync_errno;
        return false;
    }
    return close_result == 0;
}

std::string FileRouter::ObjectKey(std::string_view hash) {
    if (!IsHash(hash)) {
        return {};
    }
    std::string key;
    key.reserve(kObjectPrefix.size() + 6 + hash.size());  // "ab/cd/" and the full hash
    key.append(kObjectPrefix);
    key.append(hash.substr(0, 2)).push_back('/');
    key.append(hash.substr(2, 2)).push_back('/');
    key.append(hash);
    return key;
}

fs::path FileRouter::ResolveObject(std::string_view key) const {
    constexpr std::size_t shard_length = 6;  // "ab/cd/"
    if (!key.starts_with(kObjectPrefix) ||
        key.size() != kObjectPrefix.size() + shard_length + kHashLength) {
        return {};
    }
    const auto shards = key.substr(kObjectPrefix.size(), shard_length);
    const auto hash = key.substr(kObjectPrefix.size() + shard_length);
    if (!IsHash(hash) || shards[2] != '/' || shards[5] != '/' ||
        shards.substr(0, 2) != hash.substr(0, 2) ||
        shards.substr(3, 2) != hash.substr(2, 2)) {
        return {};
    }

    return root_ / key;
}

std::optional<FileRouter::ObjectLocation> FileRouter::PrepareObject(std::string_view hash) const {
    auto key = ObjectKey(hash);
    if (key.empty()) {
        return std::nullopt;
    }
    auto path = root_ / key;
    std::error_code error;
    bool created = fs::create_directories(path.parent_path(), error);
    if (error) {
        return std::nullopt;
    }
    return ObjectLocation{std::move(key), std::move(path), created};
}

fs::path FileRouter::UploadTempPath(std::size_t user_id, std::string_view filename) const {
    if (filename.empty() || filename == "." || filename == ".." ||
        filename.find_first_of("/\\") != std::string_view::npos ||
        filename.find('\0') != std::string_view::npos) {
        return {};
    }
    return temp_dir_ / (std::to_string(user_id) + "_" + std::string(filename));
}

#include "file_router.h"

#include <algorithm>
#include <cstdlib>
#include <stdexcept>
#include <system_error>
#include <utility>

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kObjectPrefix = "data/object/";
constexpr std::size_t kHashLength = 64;

enum class DirectoryMode { Required, AllowMissing, Create };

std::error_code CheckDirectory(const fs::path& path, DirectoryMode mode) {
    std::error_code error;
    auto status = fs::symlink_status(path, error);
    if (status.type() == fs::file_type::not_found) {
        if (mode == DirectoryMode::AllowMissing) {
            return {};
        }
        if (mode == DirectoryMode::Create) {
            if (fs::create_directory(path, error) || error) {
                return error;
            }
            // 另一个上传线程可能刚刚创建了同一个分片目录。
            status = fs::symlink_status(path, error);
        }
    }
    if (error) {
        return error;
    }
    if (fs::is_symlink(status)) {
        return std::make_error_code(std::errc::too_many_symbolic_link_levels);
    }
    if (!fs::is_directory(status)) {
        return std::make_error_code(std::errc::not_a_directory);
    }
    return {};
}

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

    data_dir_ = root_ / "data";
    temp_dir_ = data_dir_ / "tmp";
    object_dir_ = data_dir_ / "object";
    log_dir_ = root_ / "log";
    for (const fs::path* dir : {&data_dir_, &temp_dir_, &object_dir_, &log_dir_}) {
        if (auto result = CheckDirectory(*dir, DirectoryMode::Create)) {
            throw fs::filesystem_error("cannot initialize runtime directory", *dir, result);
        }
    }
}

std::string FileRouter::ObjectKey(std::string_view hash) {
    if (!IsHash(hash)) {
        return {};
    }
    return (fs::path(kObjectPrefix) / hash.substr(0, 2) / hash.substr(2, 2) / hash)
        .generic_string();
}

fs::path FileRouter::ObjectPath(std::string_view hash, bool create_shards) const {
    if (CheckDirectory(data_dir_, DirectoryMode::Required) ||
        CheckDirectory(object_dir_, DirectoryMode::Required)) {
        return {};
    }
    const auto mode = create_shards ? DirectoryMode::Create : DirectoryMode::AllowMissing;
    const auto first = object_dir_ / hash.substr(0, 2);
    if (CheckDirectory(first, mode)) {
        return {};
    }
    const auto second = first / hash.substr(2, 2);
    if (CheckDirectory(second, mode)) {
        return {};
    }
    return second / hash;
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

    auto path = ObjectPath(hash, false);
    if (path.empty()) {
        return {};
    }
    std::error_code error;
    const auto status = fs::symlink_status(path, error);
    if (!fs::is_regular_file(status) && status.type() != fs::file_type::not_found) {
        return {};
    }
    return path;
}

std::optional<FileRouter::ObjectLocation> FileRouter::PrepareObject(std::string_view hash) const {
    auto key = ObjectKey(hash);
    if (key.empty()) {
        return std::nullopt;
    }
    auto path = ObjectPath(hash, true);
    if (path.empty()) {
        return std::nullopt;
    }
    return ObjectLocation{std::move(key), std::move(path)};
}

fs::path FileRouter::UploadTempPath(std::size_t user_id, std::string_view filename) const {
    if (filename.empty() || filename == "." || filename == ".." ||
        filename.find_first_of("/\\") != std::string_view::npos ||
        filename.find('\0') != std::string_view::npos) {
        return {};
    }
    if (CheckDirectory(data_dir_, DirectoryMode::Required) ||
        CheckDirectory(temp_dir_, DirectoryMode::Required)) {
        return {};
    }
    return temp_dir_ / (std::to_string(user_id) + "_" + std::string(filename));
}

#pragma once

#include <cstddef>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>

class FileRouter {
public:
    struct ObjectLocation {
        std::string key;
        std::filesystem::path path;
    };

    static const FileRouter& Instance();

    const std::filesystem::path& Root() const noexcept { return root_; }
    const std::filesystem::path& Resources() const noexcept { return resources_; }
    const std::filesystem::path& TempDir() const noexcept { return temp_dir_; }
    const std::filesystem::path& ObjectDir() const noexcept { return object_dir_; }
    const std::filesystem::path& LogDir() const noexcept { return log_dir_; }

    // 无效哈希、存储键或文件名分别返回空字符串、空路径或空结果。
    static std::string ObjectKey(std::string_view hash);
    std::filesystem::path ResolveObject(std::string_view key) const;
    std::optional<ObjectLocation> PrepareObject(std::string_view hash) const;
    std::filesystem::path UploadTempPath(std::size_t user_id,
                                        std::string_view filename) const;

private:
    FileRouter();
    FileRouter(const FileRouter&) = delete;
    FileRouter& operator=(const FileRouter&) = delete;

    std::filesystem::path ObjectPath(std::string_view hash, bool create_shards) const;

    std::filesystem::path root_;
    std::filesystem::path resources_;
    std::filesystem::path data_dir_;
    std::filesystem::path temp_dir_;
    std::filesystem::path object_dir_;
    std::filesystem::path log_dir_;
};

#include "file_router.h"

#include <array>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

namespace fs = std::filesystem;

namespace {

constexpr std::string_view kHash =
    "abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd";
constexpr std::string_view kKey =
    "data/object/ab/cd/abcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcdabcd";

void Expect(bool condition, std::string_view reason) {
    if (!condition) {
        throw std::runtime_error(std::string(reason));
    }
}

class TempDirectory {
public:
    TempDirectory() {
        auto pattern = (fs::temp_directory_path() / "tinyweb-file-router-XXXXXX").string();
        Expect(::mkdtemp(pattern.data()) != nullptr, "could not create test directory");
        path = pattern;
    }

    ~TempDirectory() {
        std::error_code error;
        fs::remove_all(path, error);
    }

    fs::path path;
};

void SetRoot(const fs::path& path) {
    Expect(::setenv("TINYWEB_ROOT", path.c_str(), 1) == 0, "could not set TINYWEB_ROOT");
}

void ExpectStartupError(std::string_view reason) {
    try {
        FileRouter::Instance();
    } catch (const std::exception& error) {
        Expect(std::string_view(error.what()).find(reason) != std::string_view::npos,
               error.what());
        return;
    }
    throw std::runtime_error("unexpected FileRouter initialization success");
}

void CheckDirectories(const FileRouter& router, const fs::path& root) {
    Expect(router.Root() == root, "unexpected project root");
    Expect(router.Resources() == root / "resources", "unexpected resources path");
    Expect(router.TempDir() == root / "data/tmp", "unexpected temporary path");
    Expect(router.ObjectDir() == root / "data/object", "unexpected object path");
    Expect(router.LogDir() == root / "log", "unexpected log path");
    Expect(fs::is_directory(router.TempDir()), "temporary directory missing");
    Expect(fs::is_directory(router.ObjectDir()), "object directory missing");
    Expect(fs::is_directory(router.LogDir()), "log directory missing");
}

void TestStorageKeys(const FileRouter& router) {
    const auto expected_path = router.Root() / kKey;
    Expect(FileRouter::ObjectKey(kHash) == kKey, "wrong database storage key");
    Expect(router.ResolveObject(kKey) == expected_path, "wrong resolved object path");
    const auto prepared = router.PrepareObject(kHash);
    Expect(prepared && prepared->key == kKey && prepared->path == expected_path,
           "wrong prepared object location");
    Expect(fs::is_directory(expected_path.parent_path()), "missing shard directories");

    for (const auto& hash : {std::string("short"), std::string(64, 'g'), std::string(64, 'A'),
                             std::string(64, '\0')}) {
        Expect(FileRouter::ObjectKey(hash).empty(), "invalid hash was accepted");
        Expect(!router.PrepareObject(hash), "invalid hash was prepared");
        Expect(router.ResolveObject("data/object/ab/cd/" + hash).empty(),
               "storage key with an invalid hash was accepted");
    }
    for (const auto& key : {"/" + std::string(kKey), "data/object/zz/cd/" + std::string(kHash),
                            "data/object/ab/00/" + std::string(kHash),
                            "data/object/../cd/" + std::string(kHash),
                            "data/object/ab\\cd/" + std::string(kHash),
                            std::string(kKey) + '\0'}) {
        Expect(router.ResolveObject(key).empty(), "malformed object key was accepted");
    }
}

void TestSymlinks(const FileRouter& router, const fs::path& outside) {
    fs::create_directory(outside);
    fs::create_directory_symlink(outside, router.ObjectDir() / "ab");
    Expect(router.ResolveObject(kKey).empty(), "symbolic link was accepted as an object shard");
    Expect(!router.PrepareObject(kHash), "prepared an object via a symbolic link");
    Expect(fs::is_empty(outside), "object preparation modified a directory outside storage");

    fs::remove(router.ObjectDir() / "ab");
    const auto prepared = router.PrepareObject(kHash);
    Expect(prepared.has_value(), "could not prepare a regular object directory");
    std::ofstream(outside / "test.txt") << "fixture";
    fs::create_symlink(outside / "test.txt", prepared->path);
    Expect(router.ResolveObject(kKey).empty(), "symbolic link was accepted as an object file");

    fs::remove(router.TempDir());
    fs::create_directory_symlink(outside, router.TempDir());
    Expect(router.UploadTempPath(42, "test.txt").empty(),
           "symbolic link was accepted as the upload temporary directory");
}

void TestConcurrentReads(const fs::path& root) {
    std::array<const FileRouter*, 8> instances{};
    {
        std::vector<std::jthread> readers;
        for (auto& instance : instances) {
            readers.emplace_back([&instance, &root] {
                const auto& router = FileRouter::Instance();
                for (int i = 0; i < 100; ++i) {
                    if (&FileRouter::Instance() != &router ||
                        router.Resources() != root / "resources" ||
                        router.ObjectDir() != root / "data/object") {
                        return;
                    }
                }
                instance = &router;
            });
        }
    }
    for (const auto* instance : instances) {
        Expect(instance == &FileRouter::Instance(), "inconsistent concurrent FileRouter access");
    }
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        Expect(argc >= 2, "missing test case name");
        const std::string_view test = argv[1];
        const auto cwd = fs::current_path();
        if (test == "default") {
            Expect(argc == 3, "missing expected default project root");
            CheckDirectories(FileRouter::Instance(), fs::canonical(argv[2]));
        } else {
            const TempDirectory fixture;
            const auto root = fs::canonical(fixture.path) / "迁移 目录";
            fs::create_directory(root);
            SetRoot(root);

            if (test == "relative") {
                SetRoot("relative/root");
                ExpectStartupError("requires an absolute path");
            } else if (test == "missing") {
                SetRoot(root / "missing");
                ExpectStartupError("cannot resolve project root");
            } else if (test == "missing_resources") {
                ExpectStartupError("resources directory is missing");
            } else {
                fs::create_directory(root / "resources");
                if (test == "runtime_directory") {
                    std::ofstream(root / "data") << "fixture";
                    ExpectStartupError("cannot initialize runtime directory");
                } else if (test == "override") {
                    fs::create_directory_symlink(root, fixture.path / "alias");
                    SetRoot(fixture.path / "alias/.");
                    CheckDirectories(FileRouter::Instance(), root);
                } else if (test == "concurrent") {
                    TestConcurrentReads(root);
                } else if (test == "keys") {
                    TestStorageKeys(FileRouter::Instance());
                } else if (test == "symlinks") {
                    TestSymlinks(FileRouter::Instance(), fixture.path / "outside");
                } else if (test == "filenames") {
                    const auto& router = FileRouter::Instance();
                    Expect(router.UploadTempPath(42, "上传 文件.txt") ==
                               router.TempDir() / "42_上传 文件.txt",
                           "unexpected path for a valid upload filename");
                    for (auto filename : {"", ".", "..", "dir/file", "dir\\file"}) {
                        Expect(router.UploadTempPath(42, filename).empty(),
                               "invalid upload filename was accepted");
                    }
                    Expect(router.UploadTempPath(42, std::string_view("a\0b", 3)).empty(),
                           "upload filename with NUL was accepted");
                } else {
                    throw std::runtime_error("unknown test case");
                }
            }
        }
        Expect(fs::current_path() == cwd, "FileRouter changed the working directory");
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}

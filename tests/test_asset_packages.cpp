#include "platform/AssetFile.hpp"
#include "platform/StdFilesystem.hpp"
#include "core/PathUtf8.hpp"
#include <future>
#include <iostream>

using namespace engine;
using namespace engine::platform;
namespace fs = std::filesystem;
#define REQUIRE(test) do { if (!(test)) { std::cerr << "Failed: " #test << '\n'; return 1; } } while (false)

int main()
{
    const auto root = fs::current_path();
    const auto package = std::string(64,'a')+".pak";
    StdFilesystem files;
    files.SetAssetRoot(PathToUtf8(root).c_str());
    const auto name = files.ResolveAssetPath("data/Ä天空.bin");
    REQUIRE(MountAssetPackages(root, {package}));
    REQUIRE(!MountAssetPackages(root, {package, package}));
    REQUIRE(!MountAssetPackages(root, {std::string(64,'c')+".pak"}));
    REQUIRE(files.FileExists(name.c_str()));
    REQUIRE(files.FileExists(files.ResolveAssetPath("DATA/ä天空.BIN").c_str()));
    REQUIRE(files.GetFileStats(name.c_str()).sizeBytes == 2100000);
    REQUIRE(!files.WriteText(name.c_str(),"new"));
    std::string text;
    const auto save = PathToUtf8(root.parent_path()/"asset-reader-test.sav");
    REQUIRE(!files.FileExists(save.c_str()));
    REQUIRE(files.WriteText(save.c_str(),"saved") && files.ReadText(save.c_str(),text) && text == "saved");
    REQUIRE(!files.CreateDirectories(files.ResolveAssetPath("folder").c_str()));
    REQUIRE(!files.FileExists(files.ResolveAssetPath("shadow").c_str()));
    REQUIRE(files.GetFileStats(files.ResolveAssetPath("data").c_str()).isDirectory);
    std::vector<std::string> paths;
    files.ListFiles(files.ResolveAssetPath("data").c_str(), ".bin", paths);
    REQUIRE(paths.size() == 1 && PathFromUtf8(paths[0]) == PathFromUtf8(name));
    std::string empty = "x";
    REQUIRE(files.ReadText(files.ResolveAssetPath("empty").c_str(),empty) && empty.empty());
    auto read = [&] {
        std::vector<uint8_t> bytes;
        if (!files.ReadFile(name.c_str(),bytes) || bytes.size()!=2100000) return false;
        for (size_t i = 0; i < bytes.size(); ++i)
            if (bytes[i] != "abc"[i%3]) return false;
        return true;
    };
    auto other = std::async(std::launch::async,read);
    REQUIRE(read() && other.get());
    AssetInput input(PathFromUtf8(name),std::ios::binary | std::ios::ate);
    REQUIRE(input && input.tellg() == 2100000);
    input.seekg(1048576);
    REQUIRE(input.get()=='b');
    REQUIRE(MountAssetPackages(root,{std::string(64,'d')+".pak"}));
    REQUIRE(!read());
    REQUIRE(MountAssetPackages({},{}));
    REQUIRE(!files.FileExists(name.c_str()));
    REQUIRE(files.FileExists(files.ResolveAssetPath("shadow").c_str()));
    return 0;
}

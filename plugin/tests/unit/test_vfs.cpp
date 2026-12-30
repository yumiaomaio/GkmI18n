/**
 * @file test_vfs.cpp
 * @brief Unit tests for 3-layer OverlayVfs (overrides -> local-files -> local-files.zip),
 *        engine VFS loaders (TextDictionary, ResourceIndex, MasterLocal), and ZIP VFS updater commit.
 */

#include "mirror/engine/local.hpp"
#include "mirror/engine/master_local_rules.hpp"
#include "mirror/engine/vfs.hpp"
#include "shell/data/updater.hpp"

#include <miniz.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {

#define CHECK(expr)                                                                                                    \
    do {                                                                                                               \
        if (!(expr)) {                                                                                                 \
            std::cerr << "CHECK failed at " << __FILE__ << ":" << __LINE__ << ": " << #expr << "\n";                  \
            std::exit(1);                                                                                              \
        }                                                                                                              \
    } while (false)

std::filesystem::path MakeTempDir(const char* name) {
    char* envTemp = nullptr;
    size_t len = 0;
    std::filesystem::path base = std::filesystem::temp_directory_path();
    if (_dupenv_s(&envTemp, &len, "TEMP") == 0 && envTemp) {
        base = envTemp;
        std::free(envTemp);
    }
    const std::filesystem::path dir = base / name;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir, ec);
    return dir;
}

void WriteFile(const std::filesystem::path& path, std::string_view content) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    CHECK(out.is_open());
    out.write(content.data(), static_cast<std::streamsize>(content.size()));
    CHECK(out.good());
}

void CreateZip(
    const std::filesystem::path& zipPath,
    const std::vector<std::pair<std::string, std::string>>& entries
) {
    std::error_code ec;
    std::filesystem::create_directories(zipPath.parent_path(), ec);
    mz_zip_archive z{};
    const std::string utf8Path = zipPath.string();
    CHECK(mz_zip_writer_init_file(&z, utf8Path.c_str(), 0) != 0);
    for (const auto& [name, content] : entries) {
        CHECK(mz_zip_writer_add_mem(&z, name.c_str(), content.data(), content.size(), static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION)) != 0);
    }
    CHECK(mz_zip_writer_finalize_archive(&z) != 0);
    mz_zip_writer_end(&z);
}

void TestZipSlipRejected() {
    const auto dir = MakeTempDir("vfs_zip_slip");
    const auto badZip = dir / "bad.zip";
    CreateZip(badZip, {
        {"../escape.txt", "evil"},
        {"local-files/localization.json", R"({"k":"v"})"},
    });

    GakumasLocal::Vfs::OverlayVfs vfs;
    CHECK(!vfs.MountArchiveOnly(badZip));

    const auto check = GakumasLocal::Vfs::OverlayVfs::ValidateTranslationArchive(badZip);
    CHECK(!check.valid);
}

void TestOverlayPrecedenceAndEngineLoaders() {
    const auto rootDir = MakeTempDir("vfs_overlay_engine");
    const auto localFilesDir = rootDir / "local-files";
    const auto overridesDir = rootDir / "overrides";

    const std::string masterJson = R"({
        "rules": { "primaryKeys": ["id"] },
        "data": [
            { "id": "card_001", "name": "来自ZIP的卡牌名" }
        ]
    })";

    // Build a realistic GitHub-wrapped local-files.zip archive.
    CreateZip(rootDir / "local-files.zip", {
        {"GakumasTranslationData/version.txt", "2.5.0"},
        {"GakumasTranslationData/local-files/localization.json", R"({"hello":"你好ZIP","only_zip":"仅压缩包"})"},
        {"GakumasTranslationData/local-files/genericTrans/ui.json", R"({"btn_ok":"确认"})"},
        {"GakumasTranslationData/local-files/genericTrans/lyrics/home_voice_subtitles.json", R"({"enabled":true,"lines":{}})"},
        {"GakumasTranslationData/local-files/genericTrans/pCardTypes.json", R"({"i_card-test-1-000":"常"})"},
        {"GakumasTranslationData/local-files/masterTrans/ProduceCard.json", masterJson},
        {"GakumasTranslationData/local-files/resource/adv_001.txt", "ZIP ADV SCRIPT 001"},
        {"GakumasTranslationData/local-files/resource/adv_002.txt", "ZIP ADV SCRIPT 002"},
        {"GakumasTranslationData/local-files/gakumasassets", "FAKE_UNITY_FONT_BUNDLE_BYTES"},
    });

    // Place a loose override in overrides/ for adv_001.txt and localization.json.
    WriteFile(overridesDir / "resource" / "adv_001.txt", "OVERRIDE ADV SCRIPT 001");
    WriteFile(overridesDir / "localization.json", R"({"hello":"你好OVERRIDE","only_zip":"仅压缩包"})");

    auto vfs = std::make_shared<GakumasLocal::Vfs::OverlayVfs>();
    CHECK(vfs->Mount(rootDir, localFilesDir));
    CHECK(vfs->HasZipArchive());
    CHECK(vfs->ReadArchiveVersion() == "2.5.0");

    // Verify gakumasassets extraction to disk.
    CHECK(vfs->ExtractToDisk("gakumasassets", localFilesDir / "gakumasassets", false));
    CHECK(std::filesystem::is_regular_file(localFilesDir / "gakumasassets"));

    // Verify TextDictionary loads from VFS and honors overrides/ precedence.
    GakumasLocal::Local::TextDictionary textDict;
    CHECK(textDict.LoadFromVfs(*vfs));
    std::string out;
    CHECK(textDict.GetI18n("hello", &out) && out == "你好OVERRIDE");
    CHECK(textDict.GetI18n("only_zip", &out) && out == "仅压缩包");
    CHECK(textDict.GetGenericText("btn_ok", &out) && out == "确认");
    CHECK(!textDict.GetGenericText("i_card-test-1-000", &out));

    // Verify ResourceIndex builds from VFS (<1ms) and reads both overridden and pure-ZIP scripts.
    GakumasLocal::Local::ResourceIndex resIdx;
    CHECK(resIdx.BuildFromVfs(vfs) == 2);
    CHECK(resIdx.Contains("adv_001.txt"));
    CHECK(resIdx.Contains("adv_002.txt"));
    CHECK(!resIdx.Contains("adv_missing.txt"));
    CHECK(resIdx.ReadResourceText("adv_001.txt", &out) && out == "OVERRIDE ADV SCRIPT 001");
    CHECK(resIdx.ReadResourceText("adv_002.txt", &out) && out == "ZIP ADV SCRIPT 002");

    // Verify MasterLocal loads case-sensitive table directly from VFS ZIP.
    GakumasLocal::MasterLocal::Dictionary masterDict;
    CHECK(masterDict.LoadFromVfs(*vfs));
    CHECK(masterDict.TableCount() == 1);
    const auto snap = masterDict.GetSnapshot();
    CHECK(snap && snap->tables.contains("ProduceCard"));
    CHECK(masterDict.IsTranslated("来自ZIP的卡牌名"));

    // Verify FindFileByName locates home_voice_subtitles.json inside ZIP.
    CHECK(vfs->FindFileByName("home_voice_subtitles.json", 5) == "genericTrans/lyrics/home_voice_subtitles.json");
}

void TestUpdaterVfsCommitAndPreviousCleanup() {
    using namespace GkmLocalization::Data::Updater;
    const auto rootDir = MakeTempDir("vfs_updater_commit");
    const auto localFilesDir = rootDir / "local-files";
    const auto overridesDir = rootDir / "overrides";
    const auto stagingDir = rootDir / "update-staging";

    // Simulate an existing legacy unpacked install + stale previous/ backup + user override.
    WriteFile(localFilesDir / "version.txt", "1.0.0");
    WriteFile(localFilesDir / "localization.json", R"({"k":"old_loose"})");
    WriteFile(localFilesDir / "masterTrans" / "OldTable.json", "{}");
    WriteFile(localFilesDir / "resource" / "adv_old.txt", "old");
    WriteFile(rootDir / "previous" / "local-files" / "stale.txt", "stale_backup");
    WriteFile(overridesDir / "user_note.txt", "keep_me");

    // Stage a newer VFS ZIP archive.
    const std::string masterJson = R"({"rules":{"primaryKeys":["id"]},"data":[{"id":"1","name":"新词"}]})";
    CreateZip(stagingDir / "local-files.zip", {
        {"version.txt", "2.0.0"},
        {"local-files/localization.json", R"({"k":"new_zip"})"},
        {"local-files/masterTrans/ProduceCard.json", masterJson},
        {"local-files/resource/adv_new.txt", "new_adv"},
        {"local-files/gakumasassets", "NEW_FONT_BUNDLE"},
    });

    CHECK(ReadLocalVersion(rootDir) == "1.0.0");
    CHECK(ReadStagedVersion(rootDir) == "2.0.0");

    const ApplyResult apply = ApplyPendingUpdate(rootDir);
    CHECK(apply.applied);
    CHECK(!apply.error);
    CHECK(apply.appliedVersion == "2.0.0");

    // Verify local-files.zip committed, gakumasassets extracted, legacy bulk dirs & previous/ cleaned, overrides/ preserved!
    CHECK(std::filesystem::is_regular_file(rootDir / "local-files.zip"));
    CHECK(std::filesystem::is_regular_file(localFilesDir / "gakumasassets"));
    CHECK(ReadLocalVersion(rootDir) == "2.0.0");
    CHECK(!std::filesystem::exists(stagingDir));
    CHECK(!std::filesystem::exists(rootDir / "previous"));
    CHECK(!std::filesystem::exists(localFilesDir / "masterTrans"));
    CHECK(!std::filesystem::exists(localFilesDir / "resource"));
    CHECK(!std::filesystem::exists(localFilesDir / "localization.json"));
    CHECK(std::filesystem::is_regular_file(overridesDir / "user_note.txt"));

    // Mount VFS on the newly committed rootDir and verify the new ZIP serves live data.
    GakumasLocal::Vfs::OverlayVfs vfs;
    CHECK(vfs.Mount(rootDir, localFilesDir));
    CHECK(vfs.HasZipArchive());
    std::string body;
    CHECK(vfs.ReadFile("localization.json", body) && body.find("new_zip") != std::string::npos);
    CHECK(vfs.ReadFile("resource/adv_new.txt", body) && body == "new_adv");
}

void TestCorruptArchiveFallbackToLooseFiles() {
    const auto rootDir = MakeTempDir("vfs_corrupt_fallback");
    const auto localFilesDir = rootDir / L"local-files";
    const auto overrideDir = rootDir / L"overrides";

    // Write a corrupt local-files.zip alongside valid loose files and overrides.
    WriteFile(rootDir / L"local-files.zip", "not a valid zip archive");
    WriteFile(localFilesDir / L"localization.json", R"({"k":"loose_fallback"})");
    WriteFile(overrideDir / L"override.txt", "override_fallback");

    GakumasLocal::Vfs::OverlayVfs vfs;
    CHECK(vfs.Mount(rootDir, localFilesDir));
    CHECK(!vfs.HasZipArchive());

    std::string body;
    CHECK(vfs.ReadFile("localization.json", body));
    CHECK(body.find("loose_fallback") != std::string::npos);
    CHECK(vfs.ReadFile("override.txt", body));
    CHECK(body == "override_fallback");
}

} // namespace

int main() {
    TestZipSlipRejected();
    TestOverlayPrecedenceAndEngineLoaders();
    TestUpdaterVfsCommitAndPreviousCleanup();
    TestCorruptArchiveFallbackToLooseFiles();
    std::cout << "loc_unit_vfs PASS\n";
    return 0;
}

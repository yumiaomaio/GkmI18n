/**
 * @file test_updater.cpp
 * @brief Offline unit tests for translation staging and texture pack updater flows.
 */

#include "shell/data/updater.hpp"

#include <miniz.h>

#include <atomic>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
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

void WriteFile(const std::filesystem::path& path, const std::string& content) {
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out << content;
}

std::string ReadFile(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void CreateZip(
    const std::filesystem::path& zipPath,
    const std::vector<std::pair<std::string, std::string>>& entries
) {
    std::error_code ec;
    std::filesystem::create_directories(zipPath.parent_path(), ec);
    std::filesystem::remove(zipPath, ec);

    mz_zip_archive zip{};
    CHECK(mz_zip_writer_init_file(&zip, zipPath.string().c_str(), 0));
    for (const auto& [name, content] : entries) {
        CHECK(mz_zip_writer_add_mem(
            &zip,
            name.c_str(),
            content.data(),
            content.size(),
            static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION)
        ));
    }
    CHECK(mz_zip_writer_finalize_archive(&zip));
    CHECK(mz_zip_writer_end(&zip));
}

void TestStageValidationAndGitHubWrapper() {
    using namespace GkmLocalization::Data::Updater;
    const auto dir = MakeTempDir("updater_validate");
    const auto extracted = dir / "extracted";

    WriteFile(extracted / "GakumasTranslationData-main" / "version.txt", "v2.3.77");
    WriteFile(extracted / "GakumasTranslationData-main" / "local-files" / "localization.json", "{}");
    std::filesystem::create_directories(
        extracted / "GakumasTranslationData-main" / "local-files" / "masterTrans"
    );

    const StageValidationResult ok = ValidateExtractedStage(extracted);
    CHECK(ok.valid);
    CHECK(ok.version == "2.3.77");
    CHECK(ok.dataRoot == extracted / "GakumasTranslationData-main");

    std::filesystem::remove_all(extracted / "GakumasTranslationData-main" / "local-files" / "masterTrans");
    const StageValidationResult bad = ValidateExtractedStage(extracted);
    CHECK(!bad.valid);

    // Flat release ZIP layout (version.txt and local-files/ directly at extraction root).
    const auto flatExtracted = dir / "flat_extracted";
    WriteFile(flatExtracted / "version.txt", "v2.3.79");
    WriteFile(flatExtracted / "local-files" / "localization.json", "{}");
    std::filesystem::create_directories(flatExtracted / "local-files" / "masterTrans");
    const StageValidationResult flatOk = ValidateExtractedStage(flatExtracted);
    CHECK(flatOk.valid);
    CHECK(flatOk.version == "2.3.79");
    CHECK(flatOk.dataRoot == flatExtracted);
}

void TestApplyUpgradeBackupAndSkip() {
    using namespace GkmLocalization::Data::Updater;
    const auto root = MakeTempDir("updater_apply");

    {
        const auto stage = root / "update-staging" / "extracted" / "pkg-main";
        WriteFile(stage / "version.txt", "2.3.70");
        WriteFile(stage / "local-files" / "localization.json", "{\"v\":\"70\"}");
        std::filesystem::create_directories(stage / "local-files" / "masterTrans");

        const ApplyResult r = ApplyPendingUpdate(root);
        CHECK(r.applied);
        CHECK(!r.error);
        CHECK(r.appliedVersion == "2.3.70");
        CHECK(ReadFile(root / "local-files" / "localization.json") == "{\"v\":\"70\"}");
        CHECK(ReadLocalVersion(root) == "2.3.70");
        CHECK(!std::filesystem::exists(root / "update-staging"));
    }

    {
        const auto stage = root / "update-staging" / "extracted";
        WriteFile(stage / "version.txt", "2.3.77");
        WriteFile(stage / "local-files" / "localization.json", "{\"v\":\"77\"}");
        std::filesystem::create_directories(stage / "local-files" / "masterTrans");

        const ApplyResult r = ApplyPendingUpdate(root);
        CHECK(r.applied);
        CHECK(!r.error);
        CHECK(r.appliedVersion == "2.3.77");
        CHECK(ReadFile(root / "local-files" / "localization.json") == "{\"v\":\"77\"}");
        CHECK(!std::filesystem::exists(root / "previous"));
        CHECK(ReadLocalVersion(root) == "2.3.77");
    }

    {
        const auto stage = root / "update-staging" / "extracted";
        WriteFile(stage / "version.txt", "2.3.77");
        WriteFile(stage / "local-files" / "localization.json", "{\"v\":\"old\"}");
        std::filesystem::create_directories(stage / "local-files" / "masterTrans");

        const ApplyResult r = ApplyPendingUpdate(root);
        CHECK(!r.applied);
        CHECK(!r.error);
        CHECK(ReadFile(root / "local-files" / "localization.json") == "{\"v\":\"77\"}");
        CHECK(!std::filesystem::exists(root / "update-staging"));
    }
}

void TestParseDataMirrorReleaseJson() {
    using namespace GkmLocalization::Data::Updater;

    // Realistic uma.chinosk6.cn/api/gkms_trans_data payload: prefers GakumasTranslationData.zip.
    {
        const std::string json = R"({
            "tag_name": "v2.3.79",
            "name": "v2.3.79",
            "body": "  Updated translation data for latest event  ",
            "assets": [
                {
                    "name": "checksums.txt",
                    "browser_download_url": "https://uma.chinosk6.cn/download/checksums.txt"
                },
                {
                    "name": "other-data.zip",
                    "browser_download_url": "https://uma.chinosk6.cn/download/other-data.zip"
                },
                {
                    "name": "GakumasTranslationData.zip",
                    "browser_download_url": "https://uma.chinosk6.cn/download/GakumasTranslationData.zip"
                }
            ]
        })";
        const ReleaseInfo info = ParseReleaseJson(json, "GakumasTranslationData.zip");
        CHECK(info.valid);
        CHECK(info.tagName == "v2.3.79");
        CHECK(info.body == "Updated translation data for latest event");
        CHECK(info.assetName == "GakumasTranslationData.zip");
        CHECK(info.downloadUrl == "https://uma.chinosk6.cn/download/GakumasTranslationData.zip");
    }

    // Falls back to the first valid .zip asset when preferred name is absent.
    {
        const std::string json = R"({
            "tag_name": "v2.3.79",
            "body": "",
            "assets": [
                {"name": "notes.md", "browser_download_url": "https://uma.chinosk6.cn/notes.md"},
                {"name": "bad.zip", "browser_download_url": "ftp://uma.chinosk6.cn/bad.zip"},
                {"name": "gkms-trans-v2.3.79.zip", "browser_download_url": "https://uma.chinosk6.cn/gkms-trans-v2.3.79.zip"}
            ]
        })";
        const ReleaseInfo info = ParseReleaseJson(json, "GakumasTranslationData.zip");
        CHECK(info.valid);
        CHECK(info.tagName == "v2.3.79");
        CHECK(info.body.empty());
        CHECK(info.assetName == "gkms-trans-v2.3.79.zip");
        CHECK(info.downloadUrl == "https://uma.chinosk6.cn/gkms-trans-v2.3.79.zip");
    }

    // Invalid mirror payloads.
    CHECK(!ParseReleaseJson("{invalid", "GakumasTranslationData.zip").valid);
    CHECK(!ParseReleaseJson(R"({"tag_name":"","assets":[]})", "GakumasTranslationData.zip").valid);
    CHECK(!ParseReleaseJson(R"({"tag_name":"v2.3.79","assets":[{"name":"GakumasTranslationData.zip","browser_download_url":"file:///c:/bad.zip"}]})", "GakumasTranslationData.zip").valid);
}

void TestParseTextureReleaseJson() {
    using namespace GkmLocalization::Data::Updater;

    // Prefers texture2d.zip case-insensitively over earlier .zip assets.
    {
        const std::string json = R"({
            "tag_name": "v2026.05.01",
            "body": "  Updated title logo  ",
            "assets": [
                {"name": "other.zip", "browser_download_url": "https://cdn.example.com/other.zip"},
                {"name": "Texture2D.ZIP", "browser_download_url": "https://cdn.example.com/texture2d.zip"},
                {"name": "extra.zip", "browser_download_url": "https://cdn.example.com/extra.zip"}
            ]
        })";
        const TextureReleaseInfo info = ParseTextureReleaseJson(json);
        CHECK(info.valid);
        CHECK(info.tagName == "v2026.05.01");
        CHECK(info.body == "Updated title logo");
        CHECK(info.assetName == "Texture2D.ZIP");
        CHECK(info.downloadUrl == "https://cdn.example.com/texture2d.zip");
    }

    // Falls back to first .zip asset when texture2d.zip is absent.
    {
        const std::string json = R"({
            "tag_name": "2026.05.02",
            "assets": [
                {"name": "notes.txt", "browser_download_url": "https://cdn.example.com/notes.txt"},
                {"name": "pack-full.zip", "browser_download_url": "https://cdn.example.com/pack-full.zip"},
                {"name": "pack-lite.zip", "browser_download_url": "https://cdn.example.com/pack-lite.zip"}
            ]
        })";
        const TextureReleaseInfo info = ParseTextureReleaseJson(json);
        CHECK(info.valid);
        CHECK(info.tagName == "2026.05.02");
        CHECK(info.body.empty());
        CHECK(info.assetName == "pack-full.zip");
        CHECK(info.downloadUrl == "https://cdn.example.com/pack-full.zip");
    }

    // Invalid payloads.
    CHECK(!ParseTextureReleaseJson("{bad json").valid);
    CHECK(!ParseTextureReleaseJson(R"({"assets":[]})").valid);
    CHECK(!ParseTextureReleaseJson(R"({"tag_name":"1.0","assets":[{"name":"readme.txt","browser_download_url":"https://a/b"}]})").valid);
    CHECK(!ParseTextureReleaseJson(R"({"tag_name":"1.0","assets":[{"name":"texture2d.zip","browser_download_url":"file:///c:/bad.zip"}]})").valid);
}

void TestFindTextureSourceDir() {
    using namespace GkmLocalization::Data::Updater;
    const auto dir = MakeTempDir("updater_find_tex");

    WriteFile(dir / "wrapper" / "misc" / "texture_version.txt", "1.0");
    CHECK(FindTextureSourceDir(dir) == dir / "wrapper" / "misc");

    WriteFile(dir / "wrapper" / "texture2d" / "texture_version.txt", "1.0");
    CHECK(FindTextureSourceDir(dir) == dir / "wrapper" / "texture2d");

    const auto emptyDir = MakeTempDir("updater_find_tex_empty");
    CHECK(FindTextureSourceDir(emptyDir).empty());
}

void TestInstallTextureArchiveAndCallback() {
    using namespace GkmLocalization::Data::Updater;
    const auto root = MakeTempDir("updater_tex_install");
    const auto zips = MakeTempDir("updater_tex_zips");

    std::atomic<int> callbackCalls{0};
    Initialize(root);
    SetTextureUpdatedCallback([&] { ++callbackCalls; });

    const UpdateStatusSnapshot initial = GetStatusSnapshot();
    CHECK(initial.activeDownloadKind == DownloadKind::None);
    CHECK(initial.activeDownloadPhase == DownloadPhase::Idle);
    CHECK(initial.downloadProgress < 0.0f);

    // Initial install from nested wrapper/texture2d archive.
    const auto zipV1 = zips / "tex_v1.zip";
    CreateZip(zipV1, {
        {"release-v1/texture2d/texture_version.txt", "v1.0.0\n"},
        {"release-v1/texture2d/image/img_logo.png", "PNG_V1"},
    });
    const TextureInstallResult r1 = InstallTextureArchiveFromFile(zipV1, root, "v1.0.0");
    CHECK(r1.installed);
    CHECK(r1.version == "v1.0.0");
    CHECK(callbackCalls.load() == 1);
    CHECK(ReadLocalTextureVersion(root) == "v1.0.0");
    CHECK(std::string(GetTextureVersionCStr()) == "v1.0.0");
    CHECK(ReadFile(root / "texture2d" / "image" / "img_logo.png") == "PNG_V1");
    CHECK(!std::filesystem::exists(root / "update-staging-texture"));

    // Upgrade swaps live directory and cleans up temporary previous-texture2d/ backup on success.
    WriteFile(root / "texture2d" / "image" / "comic" / "4ko" / "img_general_comic4_0001.png", "COMIC_KEEP");
    WriteFile(root / "texture2d" / "image" / "comic" / "comic_version.txt", "1.0.2");
    const auto zipV2 = zips / "tex_v2.zip";
    CreateZip(zipV2, {
        {"texture_version.txt", "v2.0.0"},
        {"image/img_logo.png", "PNG_V2"},
    });
    const TextureInstallResult r2 = InstallTextureArchiveFromFile(zipV2, root, "v2.0.0");
    CHECK(r2.installed);
    CHECK(r2.version == "v2.0.0");
    CHECK(callbackCalls.load() == 2);
    CHECK(ReadFile(root / "texture2d" / "image" / "img_logo.png") == "PNG_V2");
    // A base pack never owns image/comic; existing comics must survive the swap.
    CHECK(ReadFile(root / "texture2d" / "image" / "comic" / "4ko" / "img_general_comic4_0001.png") == "COMIC_KEEP");
    CHECK(ReadLocalComicVersion(root) == "1.0.2");
    CHECK(!std::filesystem::exists(root / "previous-texture2d"));

    // Version mismatch must fail without clobbering existing texture2d/.
    const auto zipMismatch = zips / "tex_mismatch.zip";
    CreateZip(zipMismatch, {
        {"texture2d/texture_version.txt", "v9.9.9"},
        {"texture2d/image/img_logo.png", "PNG_BAD"},
    });
    const TextureInstallResult rBadVer = InstallTextureArchiveFromFile(zipMismatch, root, "v2.1.0");
    CHECK(!rBadVer.installed);
    CHECK(callbackCalls.load() == 2);
    CHECK(ReadLocalTextureVersion(root) == "v2.0.0");
    CHECK(ReadFile(root / "texture2d" / "image" / "img_logo.png") == "PNG_V2");

    // Missing texture_version.txt must fail without clobbering existing texture2d/.
    const auto zipMissingVer = zips / "tex_missing.zip";
    CreateZip(zipMissingVer, {
        {"texture2d/image/img_logo.png", "PNG_NO_VER"},
    });
    const TextureInstallResult rMissing = InstallTextureArchiveFromFile(zipMissingVer, root, "v3.0.0");
    CHECK(!rMissing.installed);
    CHECK(callbackCalls.load() == 2);
    CHECK(ReadFile(root / "texture2d" / "image" / "img_logo.png") == "PNG_V2");

    const UpdateStatusSnapshot after = GetStatusSnapshot();
    CHECK(after.textureVersion == "v2.0.0");
    CHECK(!after.textureUpdatePending);
    CHECK(after.activeDownloadKind == DownloadKind::None);
    CHECK(after.activeDownloadPhase == DownloadPhase::Idle);

    Shutdown();
}

void TestComicPackParserAndInstall() {
    using namespace GkmLocalization::Data::Updater;

    // Comic release prefers texture2d-comic.zip even when other ZIP assets are listed first.
    {
        const std::string json = R"({
            "tag_name": "1.0.2",
            "body": "Comic pack",
            "assets": [
                {"name": "texture2d.zip", "browser_download_url": "https://cdn.example.com/texture2d.zip"},
                {"name": "texture2d-comic.zip", "browser_download_url": "https://cdn.example.com/texture2d-comic.zip"}
            ]
        })";
        const TextureReleaseInfo info = ParseComicReleaseJson(json);
        CHECK(info.valid);
        CHECK(info.tagName == "1.0.2");
        CHECK(info.assetName == "texture2d-comic.zip");
        CHECK(info.downloadUrl == "https://cdn.example.com/texture2d-comic.zip");
    }

    const auto root = MakeTempDir("updater_comic_install");
    const auto zips = MakeTempDir("updater_comic_zips");
    std::atomic<int> callbackCalls{0};
    Initialize(root);
    SetTextureUpdatedCallback([&] { ++callbackCalls; });

    WriteFile(root / "texture2d" / "texture_version.txt", "1.0.18");
    WriteFile(root / "texture2d" / "image" / "img_logo.png", "BASE_PNG");
    WriteFile(root / "texture2d" / "image" / "comic" / "1ko" / "img_general_comic_0001.png", "OLD_COMIC");
    CHECK(ReadLocalComicVersion(root) == "legacy");

    const auto comicZip = zips / "texture2d-comic.zip";
    CreateZip(comicZip, {
        {"texture2d-comic/comic_version.txt", "1.0.2\n"},
        {"texture2d-comic/image/comic/1ko/img_general_comic_0001.png", "NEW_1KO"},
        {"texture2d-comic/image/comic/4ko/img_general_comic4_0001.png", "NEW_4KO"},
        {"texture2d-comic/image/comic/4ko/img_general_comic4_0001-thumb.png", "NEW_THUMB"},
    });
    const TextureInstallResult installed = InstallComicArchiveFromFile(comicZip, root, "1.0.2");
    CHECK(installed.installed);
    CHECK(installed.version == "1.0.2");
    CHECK(callbackCalls.load() == 1);
    CHECK(ReadLocalComicVersion(root) == "1.0.2");
    CHECK(ReadFile(root / "texture2d" / "image" / "comic" / "1ko" / "img_general_comic_0001.png") == "NEW_1KO");
    CHECK(ReadFile(root / "texture2d" / "image" / "comic" / "4ko" / "img_general_comic4_0001-thumb.png") == "NEW_THUMB");
    // Comic install must leave the base texture pack untouched.
    CHECK(ReadFile(root / "texture2d" / "image" / "img_logo.png") == "BASE_PNG");
    CHECK(ReadLocalTextureVersion(root) == "1.0.18");

    // Version mismatch must fail without replacing the live comic directory.
    const auto mismatchZip = zips / "comic_mismatch.zip";
    CreateZip(mismatchZip, {
        {"texture2d-comic/comic_version.txt", "9.9.9"},
        {"texture2d-comic/image/comic/1ko/img_general_comic_0002.png", "BAD"},
    });
    const TextureInstallResult mismatch = InstallComicArchiveFromFile(mismatchZip, root, "1.0.3");
    CHECK(!mismatch.installed);
    CHECK(callbackCalls.load() == 1);
    CHECK(ReadLocalComicVersion(root) == "1.0.2");
    CHECK(ReadFile(root / "texture2d" / "image" / "comic" / "1ko" / "img_general_comic_0001.png") == "NEW_1KO");

    // Missing comic payload directories must be rejected.
    const auto badZip = zips / "comic_bad.zip";
    CreateZip(badZip, {
        {"texture2d-comic/comic_version.txt", "1.0.3"},
        {"texture2d-comic/image/comic/other/readme.txt", "nope"},
    });
    CHECK(!InstallComicArchiveFromFile(badZip, root, "1.0.3").installed);
    CHECK(ReadLocalComicVersion(root) == "1.0.2");

    Shutdown();
}

} // namespace

int main() {
    TestStageValidationAndGitHubWrapper();
    TestApplyUpgradeBackupAndSkip();
    TestParseDataMirrorReleaseJson();
    TestParseTextureReleaseJson();
    TestFindTextureSourceDir();
    TestInstallTextureArchiveAndCallback();
    TestComicPackParserAndInstall();
    std::cout << "loc_unit_updater PASS\n";
    return 0;
}

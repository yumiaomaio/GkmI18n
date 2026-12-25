/**
 * @file test_zip_archive.cpp
 * @brief Unit tests for streaming ZIP extraction, path traversal defense, and size guards.
 */

#include "shell/data/zip_archive.hpp"
#include "shell/host/text_util.hpp"

#include <miniz.h>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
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

std::string ReadAll(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}

void CreateTestZip(
    const std::filesystem::path& zipPath,
    const std::vector<std::pair<std::string, std::string>>& entries
) {
    mz_zip_archive zip{};
    mz_zip_zero_struct(&zip);
    const std::string utf8 = GkmLocalization::TextUtil::WideToUtf8(zipPath.wstring());
    CHECK(mz_zip_writer_init_file(&zip, utf8.c_str(), 0));
    for (const auto& [name, content] : entries) {
        const auto level = static_cast<mz_uint>(MZ_DEFAULT_COMPRESSION);
        if (!name.empty() && name.back() == '/') {
            CHECK(mz_zip_writer_add_mem(&zip, name.c_str(), nullptr, 0, level));
        } else {
            CHECK(mz_zip_writer_add_mem(&zip, name.c_str(), content.data(), content.size(), level));
        }
    }
    CHECK(mz_zip_writer_finalize_archive(&zip));
    CHECK(mz_zip_writer_end(&zip));
}

void TestPathValidation() {
    using namespace GkmLocalization::Data::ZipArchive;
    std::filesystem::path rel;
    bool isDir = false;
    std::string err;

    CHECK(ValidateRelativeEntryPath("local-files/localization.json", rel, isDir, err));
    CHECK(!isDir);
    CHECK(rel == std::filesystem::path(L"local-files") / L"localization.json");

    CHECK(ValidateRelativeEntryPath("local-files/masterTrans/", rel, isDir, err));
    CHECK(isDir);

    CHECK(!ValidateRelativeEntryPath("../escape.txt", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("a/../../escape.txt", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("/abs/path.txt", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("\\\\server\\share\\file.txt", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("C:/Windows/System32/bad.dll", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("local-files/CON", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("local-files/nul.json", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("local-files/COM1.txt", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("local-files/lpt9.dat", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("local-files/trailing.", rel, isDir, err));
    CHECK(!ValidateRelativeEntryPath("local-files/bad:stream", rel, isDir, err));
}

void TestStreamingExtractionAndGuards() {
    using namespace GkmLocalization::Data::ZipArchive;
    const auto dir = MakeTempDir("zip_archive_test");
    const auto zipPath = dir / "sample.zip";
    const auto outDir = dir / "out";

    CreateTestZip(zipPath, {
        {"repo-main/", ""},
        {"repo-main/version.txt", "2.3.77\n"},
        {"repo-main/local-files/masterTrans/", ""},
        {"repo-main/local-files/localization.json", "{\"ok\":true}"},
    });

    const ExtractResult res = ExtractToDirectory(zipPath, outDir);
    CHECK(res.ok);
    CHECK(res.filesExtracted == 2);
    CHECK(std::filesystem::is_directory(outDir / "repo-main" / "local-files" / "masterTrans"));
    CHECK(ReadAll(outDir / "repo-main" / "version.txt") == "2.3.77\n");
    CHECK(ReadAll(outDir / "repo-main" / "local-files" / "localization.json") == "{\"ok\":true}");

    const auto tinyOut = dir / "tiny";
    ExtractOptions tinyOpts{.maxTotalBytes = 10, .maxEntryBytes = 10, .maxEntries = 10};
    const ExtractResult quotaFail = ExtractToDirectory(zipPath, tinyOut, tinyOpts);
    CHECK(!quotaFail.ok);

    const auto evilZip = dir / "evil.zip";
    const auto evilOut = dir / "evil_out";
    CreateTestZip(evilZip, {
        {"safe.txt", "hello"},
        {"../escape.txt", "boom"},
    });
    const ExtractResult evilRes = ExtractToDirectory(evilZip, evilOut);
    CHECK(!evilRes.ok);
    CHECK(!std::filesystem::exists(dir / "escape.txt"));
}

} // namespace

int main() {
    TestPathValidation();
    TestStreamingExtractionAndGuards();
    std::cout << "loc_unit_zip_archive PASS\n";
    return 0;
}

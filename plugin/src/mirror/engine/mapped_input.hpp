#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <vector>
#include <windows.h>

namespace GakumasLocal {
    // LOCAL PATCH: Windows-only implementation mirroring upstream MappedInput.hpp.
    // Input is needed only during parsing. No index points into the file.
    class MappedInput {
        const char* view = nullptr;
        std::vector<char> bytes;
        size_t length = 0;

    public:
        explicit MappedInput(const std::filesystem::path& path) {
            HANDLE fd = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (fd != INVALID_HANDLE_VALUE) {
                LARGE_INTEGER size{};
                if (GetFileSizeEx(fd, &size) && size.QuadPart > 0) {
                    HANDLE mapping = CreateFileMappingW(fd, nullptr, PAGE_READONLY, 0, 0, nullptr);
                    if (mapping) {
                        view = static_cast<const char*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
                        if (view) length = static_cast<size_t>(size.QuadPart);
                        CloseHandle(mapping);
                    }
                }
                CloseHandle(fd);
            }
            if (view) return;
            std::ifstream in(path, std::ios::binary | std::ios::ate);
            if (!in) return;
            const auto endPos = in.tellg();
            if (endPos <= 0) return;
            bytes.resize(static_cast<size_t>(endPos));
            if (in.seekg(0).read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
                length = bytes.size();
            }
        }

        MappedInput(const MappedInput&) = delete;
        MappedInput& operator=(const MappedInput&) = delete;

        ~MappedInput() {
            if (view) UnmapViewOfFile(view);
        }

        [[nodiscard]] size_t size() const noexcept { return length; }
        [[nodiscard]] const char* data() const noexcept { return view ? view : bytes.data(); }
    };
}

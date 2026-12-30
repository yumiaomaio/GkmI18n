/**
 * @file texture_hooks.cpp
 * @brief Mirror of upstream HookTexture.cpp Unity 6 active path (CanvasRenderer.SetTexture).
 *
 * Key Mechanisms:
 * - Resolves texture2d root under <rootDir>/texture2d with fallback to <localFilesDir>/texture2d.
 * - Portable sactx hash-stripping matches upstream GetPortableSactxTextureName().
 * - Tracks scannedRoots separately so empty directories are scanned exactly once.
 * - Negative lookup cache (missedTextureNames) eliminates repeated filesystem syscalls on misses.
 * - Uses CallStatic<bool> for UnityEngine.Object.IsNativeObjectAlive and pointer-sized GCHandles.
 */

#include "mirror/hooks/texture_hooks.hpp"

#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"
#include "shell/host/runtime.hpp"
#include "shell/host/text_util.hpp"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace GkmLocalization::MirrorHooks::Texture {
namespace {

using Il2Cpp::Il2CppClass;
using Il2Cpp::Il2CppGcHandle;
using Il2Cpp::Il2CppObject;
using Il2Cpp::Il2CppString;
using Il2Cpp::MethodInfo;

using SetTextureFn = void (*)(void*, void*, const MethodInfo*);
SetTextureFn canvasRendererSetTextureOrig = nullptr;

enum class TextureCategory {
    Image,
    Atlas,
    Others,
};

struct CachedTextureMethods {
    Il2CppClass* texture2DClass = nullptr;
    const MethodInfo* objectGetName = nullptr;
    const MethodInfo* objectSetHideFlags = nullptr;
    const MethodInfo* isNativeObjectAlive = nullptr;
    const MethodInfo* texture2DCtor = nullptr;
    const MethodInfo* fileReadAllBytes = nullptr;
    const MethodInfo* imageLoadImage = nullptr;
};

constexpr int32_t kHideFlagsDontUnloadUnusedAsset = 32;

std::mutex textureMutex;
std::filesystem::path textureRootDir;
CachedTextureMethods methods{};
std::atomic<uint32_t> replacedTextureCount{0};
std::atomic<uint64_t> refreshRevision{0};
uint64_t appliedRefreshRevision = 0;

void ApplyPendingRefresh() noexcept;

std::unordered_map<std::string, Il2CppGcHandle> loadedTextureHandles;
// LOCAL PATCH: Separate scannedRoots set prevents re-scanning empty directories on every call.
std::unordered_set<std::string> scannedRoots;
std::unordered_map<std::string, std::unordered_map<std::string, std::vector<std::filesystem::path>>>
    recursiveTexturePathIndex;
// LOCAL PATCH: Negative lookup cache avoids repeated filesystem syscalls for untranslated textures.
std::unordered_set<std::string, TextUtil::TransparentStringHash, TextUtil::TransparentStringEqual>
    missedTextureNames;

std::string NormalizeKey(const std::filesystem::path& path) {
    std::string key = TextUtil::WideToUtf8(path.lexically_normal().generic_wstring());
    std::replace(key.begin(), key.end(), '\\', '/');
    return key;
}

std::string_view BaseNameUtf8(std::string_view value) noexcept {
    const size_t pos = value.find_last_of("/\\");
    return (pos == std::string_view::npos) ? value : value.substr(pos + 1);
}

bool IsHexHashPart(std::string_view value) noexcept {
    if (value.size() != 8) {
        return false;
    }
    for (const char ch : value) {
        const bool ok = (ch >= '0' && ch <= '9')
            || (ch >= 'a' && ch <= 'f')
            || (ch >= 'A' && ch <= 'F');
        if (!ok) {
            return false;
        }
    }
    return true;
}

std::vector<std::string_view> SplitView(std::string_view value, char delimiter) {
    std::vector<std::string_view> parts;
    size_t start = 0;
    while (start <= value.size()) {
        const size_t end = value.find(delimiter, start);
        if (end == std::string_view::npos) {
            parts.emplace_back(value.substr(start));
            break;
        }
        parts.emplace_back(value.substr(start, end - start));
        start = end + 1;
    }
    return parts;
}

std::string GetPortableSactxTextureName(std::string_view objectName) {
    std::string fileName(BaseNameUtf8(objectName));
    if (fileName.ends_with(".png")) {
        fileName.resize(fileName.size() - 4);
    }

    const auto parts = SplitView(fileName, '-');
    if (parts.size() < 5 || parts[0] != "sactx" || parts[2].find('x') == std::string_view::npos) {
        return {};
    }

    const size_t atlasEnd = IsHexHashPart(parts.back()) ? parts.size() - 1 : parts.size();
    if (atlasEnd <= 4) {
        return {};
    }

    std::string portable;
    portable.append(parts[0]);
    portable.push_back('-');
    portable.append(parts[1]);
    portable.push_back('-');
    portable.append(parts[2]);
    for (size_t i = 4; i < atlasEnd; ++i) {
        portable.push_back('-');
        portable.append(parts[i]);
    }
    return portable;
}

TextureCategory GetTextureCategory(std::string_view textureName) {
    const std::string lower = TextUtil::AsciiToLower(BaseNameUtf8(textureName));
    if (lower.starts_with("img")) {
        return TextureCategory::Image;
    }
    if (lower.starts_with("sactx")) {
        return TextureCategory::Atlas;
    }
    return TextureCategory::Others;
}

std::string_view CategoryDirName(TextureCategory category) noexcept {
    switch (category) {
    case TextureCategory::Image:
        return "image";
    case TextureCategory::Atlas:
        return "atlas";
    case TextureCategory::Others:
    default:
        return "others";
    }
}

void AddCandidate(std::vector<std::filesystem::path>& candidates, const std::filesystem::path& path) {
    if (path.empty()) {
        return;
    }
    if (std::find(candidates.begin(), candidates.end(), path) == candidates.end()) {
        candidates.emplace_back(path);
    }
    if (!path.has_extension()) {
        std::filesystem::path pngPath = path;
        pngPath += ".png";
        if (std::find(candidates.begin(), candidates.end(), pngPath) == candidates.end()) {
            candidates.emplace_back(std::move(pngPath));
        }
    }
}

void ReleaseHandle(Il2CppGcHandle& handle) noexcept {
    if (handle) {
        const auto& api = Il2Cpp::GetApi();
        if (api.gchandle_free) {
            api.gchandle_free(handle);
        }
        handle = 0;
    }
}

void* GetHandleTarget(Il2CppGcHandle handle) noexcept {
    if (!handle) {
        return nullptr;
    }
    const auto& api = Il2Cpp::GetApi();
    return api.gchandle_get_target ? api.gchandle_get_target(handle) : nullptr;
}

Il2CppGcHandle NewHandle(void* obj) noexcept {
    if (!obj) {
        return 0;
    }
    const auto& api = Il2Cpp::GetApi();
    return api.gchandle_new ? api.gchandle_new(reinterpret_cast<Il2CppObject*>(obj), false) : 0;
}

// LOCAL PATCH: CallStatic<bool> for UnityEngine.Object.IsNativeObjectAlive.
bool IsNativeObjectAlive(void* obj) noexcept {
    if (!obj) {
        return false;
    }
    if (!methods.isNativeObjectAlive || !Il2Cpp::MethodPointer(methods.isNativeObjectAlive)) {
        return true;
    }
    return Il2Cpp::CallStatic<bool>(methods.isNativeObjectAlive, obj);
}

void ResolveMethods() {
    methods = {};
    methods.texture2DClass = Il2Cpp::FindClass("UnityEngine.CoreModule.dll", "UnityEngine", "Texture2D");
    if (methods.texture2DClass) {
        static constexpr const char* kIntIntArgs[] = {"System.Int32", "System.Int32"};
        methods.texture2DCtor = Il2Cpp::FindMethod(methods.texture2DClass, ".ctor", 2, kIntIntArgs);
        if (!methods.texture2DCtor) {
            methods.texture2DCtor = Il2Cpp::FindMethod(methods.texture2DClass, ".ctor", 2);
        }
    }

    if (Il2CppClass* objectClass = Il2Cpp::FindClass("UnityEngine.CoreModule.dll", "UnityEngine", "Object")) {
        methods.objectGetName = Il2Cpp::FindMethod(objectClass, "get_name", 0);
        static constexpr const char* kIntArg[] = {"System.Int32"};
        methods.objectSetHideFlags = Il2Cpp::FindMethod(objectClass, "set_hideFlags", 1, kIntArg);
        if (!methods.objectSetHideFlags) {
            methods.objectSetHideFlags = Il2Cpp::FindMethod(objectClass, "set_hideFlags", 1);
        }
        static constexpr const char* kObjArg[] = {"UnityEngine.Object"};
        methods.isNativeObjectAlive = Il2Cpp::FindMethod(objectClass, "IsNativeObjectAlive", 1, kObjArg);
        if (!methods.isNativeObjectAlive) {
            methods.isNativeObjectAlive = Il2Cpp::FindMethod(objectClass, "IsNativeObjectAlive", 1);
        }
    }

    if (Il2CppClass* fileClass = Il2Cpp::FindClass("mscorlib.dll", "System.IO", "File")) {
        static constexpr const char* kStrArg[] = {"System.String"};
        methods.fileReadAllBytes = Il2Cpp::FindMethod(fileClass, "ReadAllBytes", 1, kStrArg);
        if (!methods.fileReadAllBytes) {
            methods.fileReadAllBytes = Il2Cpp::FindMethod(fileClass, "ReadAllBytes", 1);
        }
    }

    static constexpr const char* kLoadImageArgs[] = {
        "UnityEngine.Texture2D",
        "System.Byte[]",
        "System.Boolean",
    };
    methods.imageLoadImage = Il2Cpp::FindMethod(
        "UnityEngine.ImageConversionModule.dll",
        "UnityEngine",
        "ImageConversion",
        "LoadImage",
        3,
        kLoadImageArgs
    );
    if (!methods.imageLoadImage) {
        methods.imageLoadImage = Il2Cpp::FindMethod(
            "UnityEngine.CoreModule.dll",
            "UnityEngine",
            "ImageConversion",
            "LoadImage",
            3,
            kLoadImageArgs
        );
    }
}

bool IsTexture2D(void* obj) noexcept {
    if (!obj || !methods.texture2DClass) {
        return false;
    }
    const auto& api = Il2Cpp::GetApi();
    auto* il2Obj = reinterpret_cast<Il2CppObject*>(obj);
    Il2CppClass* objClass = api.object_get_class ? api.object_get_class(il2Obj) : il2Obj->klass;
    if (!objClass) {
        return false;
    }
    if (objClass == methods.texture2DClass) {
        return true;
    }
    return api.class_is_assignable_from && api.class_is_assignable_from(methods.texture2DClass, objClass);
}

void AppendRecursiveCandidates(
    const std::filesystem::path& basePath,
    const std::string& lookupName,
    std::vector<std::filesystem::path>& outCandidates
) {
    if (lookupName.empty()) {
        return;
    }

    const std::string baseKey = NormalizeKey(basePath);
    bool needsScan = false;
    {
        std::scoped_lock lock(textureMutex);
        needsScan = !scannedRoots.contains(baseKey);
    }

    if (needsScan) {
        std::unordered_map<std::string, std::vector<std::filesystem::path>> built;
        std::error_code ec;
        if (std::filesystem::is_directory(basePath, ec)) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(
                     basePath, std::filesystem::directory_options::skip_permission_denied, ec)) {
                if (ec) {
                    break;
                }
                std::error_code fileEc;
                if (!entry.is_regular_file(fileEc) || fileEc) {
                    continue;
                }
                const auto& path = entry.path();
                if (TextUtil::AsciiToLower(TextUtil::WideToUtf8(path.extension().wstring())) != ".png") {
                    continue;
                }
                const std::string fileName = TextUtil::WideToUtf8(path.filename().wstring());
                const std::string stemName = TextUtil::WideToUtf8(path.stem().wstring());
                built[fileName].emplace_back(path);
                if (stemName != fileName) {
                    built[stemName].emplace_back(path);
                }
            }
        }

        std::scoped_lock lock(textureMutex);
        scannedRoots.insert(baseKey);
        recursiveTexturePathIndex.insert_or_assign(baseKey, std::move(built));
    }

    std::scoped_lock lock(textureMutex);
    if (const auto rootIt = recursiveTexturePathIndex.find(baseKey);
        rootIt != recursiveTexturePathIndex.end()) {
        if (const auto fileIt = rootIt->second.find(lookupName); fileIt != rootIt->second.end()) {
            outCandidates.insert(outCandidates.end(), fileIt->second.begin(), fileIt->second.end());
        }
    }
}

std::vector<std::filesystem::path> FindCandidates(std::string_view textureName) {
    std::vector<std::filesystem::path> candidates;
    if (textureName.empty()) {
        return candidates;
    }

    ApplyPendingRefresh();
    std::filesystem::path root;
    {
        std::scoped_lock lock(textureMutex);
        root = textureRootDir;
    }
    if (root.empty()) {
        return candidates;
    }

    const std::filesystem::path assetPath(TextUtil::Utf8ToWide(textureName));
    const std::string fileName(BaseNameUtf8(textureName));
    const std::string lowerName = TextUtil::AsciiToLower(fileName);
    const bool four = lowerName.starts_with("img_general_comic4_");
    const bool one = !four && lowerName.starts_with("img_general_comic_");
    std::filesystem::path basePath;
    if (four || one) {
        if (!Config::EnableComicTextures()) {
            return candidates;
        }
        basePath = root / "image" / "comic" / (four ? "4ko" : "1ko");
    } else {
        basePath = root / CategoryDirName(GetTextureCategory(fileName));
    }


    AddCandidate(candidates, basePath / assetPath);
    if (assetPath.has_parent_path()) {
        AddCandidate(candidates, basePath / std::filesystem::path(TextUtil::Utf8ToWide(fileName)));
    }
    AppendRecursiveCandidates(basePath, fileName, candidates);

    const std::string portableName = GetPortableSactxTextureName(fileName);
    if (!portableName.empty()) {
        AddCandidate(candidates, basePath / std::filesystem::path(TextUtil::Utf8ToWide(portableName)));
        AppendRecursiveCandidates(basePath, portableName, candidates);
    }
    return candidates;
}

void* LoadLocalTexture2D(const std::filesystem::path& path) {
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return nullptr;
    }

    const std::string cacheKey = NormalizeKey(path);
    {
        Il2CppGcHandle existingHandle = 0;
        void* cached = nullptr;
        {
            std::scoped_lock lock(textureMutex);
            if (const auto it = loadedTextureHandles.find(cacheKey); it != loadedTextureHandles.end()) {
                existingHandle = it->second;
                cached = GetHandleTarget(existingHandle);
            }
        }
        if (existingHandle) {
            if (cached && IsNativeObjectAlive(cached)) {
                return cached;
            }
            std::scoped_lock lock(textureMutex);
            if (const auto it = loadedTextureHandles.find(cacheKey);
                it != loadedTextureHandles.end() && it->second == existingHandle) {
                ReleaseHandle(it->second);
                loadedTextureHandles.erase(it);
                replacedTextureCount.store(static_cast<uint32_t>(loadedTextureHandles.size()), std::memory_order_relaxed);
            }
        }
    }

    const auto& api = Il2Cpp::GetApi();
    if (!methods.texture2DClass || !api.object_new
        || !Il2Cpp::MethodPointer(methods.texture2DCtor)
        || !Il2Cpp::MethodPointer(methods.fileReadAllBytes)
        || !Il2Cpp::MethodPointer(methods.imageLoadImage)) {
        return nullptr;
    }

    Il2CppString* pathStr = Il2Cpp::NewStringWide(path.wstring());
    if (!pathStr) {
        return nullptr;
    }

    void* fileBytes = Il2Cpp::CallStatic<void*>(methods.fileReadAllBytes, pathStr);
    if (!fileBytes) {
        return nullptr;
    }

    void* texture = api.object_new(methods.texture2DClass);
    if (!texture) {
        return nullptr;
    }
    Il2Cpp::CallInstance<void>(methods.texture2DCtor, texture, 2, 2);

    const bool loaded = Il2Cpp::CallStatic<bool>(methods.imageLoadImage, texture, fileBytes, false);
    if (!loaded) {
        Runtime::Log(
            GKM_PLUGIN_LOG_WARN,
            "ImageConversion.LoadImage failed for '{}'.",
            TextUtil::WideToUtf8(path.wstring())
        );
        return nullptr;
    }

    if (methods.objectSetHideFlags && Il2Cpp::MethodPointer(methods.objectSetHideFlags)) {
        Il2Cpp::CallInstance<void>(methods.objectSetHideFlags, texture, kHideFlagsDontUnloadUnusedAsset);
    }

    const Il2CppGcHandle handle = NewHandle(texture);
    if (handle) {
        std::scoped_lock lock(textureMutex);
        if (auto it = loadedTextureHandles.find(cacheKey); it != loadedTextureHandles.end()) {
            ReleaseHandle(it->second);
        }
        loadedTextureHandles.insert_or_assign(cacheKey, handle);
        replacedTextureCount.store(static_cast<uint32_t>(loadedTextureHandles.size()), std::memory_order_relaxed);
    }
    return texture;
}

void* ReplaceTextureByObjectName(void* texture) {
    if (!texture || !Config::IsEnabled() || !Config::ReplaceTexture()) {
        return texture;
    }
    ApplyPendingRefresh();
    if (!IsTexture2D(texture) || !methods.objectGetName || !Il2Cpp::MethodPointer(methods.objectGetName)) {
        return texture;
    }

    Il2CppString* nameObj = Il2Cpp::CallInstance<Il2CppString*>(methods.objectGetName, texture);
    if (!nameObj) {
        return texture;
    }
    const std::string textureName = Il2Cpp::ManagedStringToUtf8(nameObj);
    if (textureName.empty()) {
        return texture;
    }
    {
        const std::string lowerName = TextUtil::AsciiToLower(BaseNameUtf8(textureName));
        const bool comic = lowerName.starts_with("img_general_comic_") ||
            lowerName.starts_with("img_general_comic4_");
        // Do not poison the miss cache while comic replacement is disabled.
        if (comic && !Config::EnableComicTextures()) {
            return texture;
        }
    }

    {
        std::scoped_lock lock(textureMutex);
        if (missedTextureNames.contains(textureName)) {
            return texture;
        }
    }

    const auto candidates = FindCandidates(textureName);
    for (const auto& candidate : candidates) {
        if (void* replacement = LoadLocalTexture2D(candidate)) {
            return replacement;
        }
    }

    std::scoped_lock lock(textureMutex);
    missedTextureNames.insert(textureName);
    return texture;
}

void CanvasRenderer_SetTexture_Hook(void* self, void* texture, const MethodInfo* method) {
    if (!canvasRendererSetTextureOrig) {
        return;
    }
    void* effectiveTexture = texture;
    try {
        effectiveTexture = ReplaceTextureByObjectName(texture);
    } catch (...) {
        effectiveTexture = texture;
    }
    canvasRendererSetTextureOrig(self, effectiveTexture, method);
}

void ReleaseCachesLocked() noexcept {
    for (auto& [key, handle] : loadedTextureHandles) {
        (void)key;
        ReleaseHandle(handle);
    }
    loadedTextureHandles.clear();
    replacedTextureCount.store(0, std::memory_order_relaxed);
    scannedRoots.clear();
    recursiveTexturePathIndex.clear();
    missedTextureNames.clear();
}

void ApplyPendingRefresh() noexcept {
    const uint64_t revision = refreshRevision.load(std::memory_order_acquire);
    if (revision == 0) {
        return;
    }
    {
        std::scoped_lock lock(textureMutex);
        if (appliedRefreshRevision == revision) {
            return;
        }
        appliedRefreshRevision = revision;
        ReleaseCachesLocked();
    }
}

} // namespace

void SetRootDirs(
    const std::filesystem::path& rootDir,
    const std::filesystem::path& localFilesDir
) {
    std::filesystem::path resolved;
    std::error_code ec;
    const std::filesystem::path primary = rootDir / "texture2d";
    const std::filesystem::path fallback = localFilesDir / "texture2d";
    if (!rootDir.empty() && std::filesystem::is_directory(primary, ec)) {
        resolved = primary;
    } else if (!localFilesDir.empty() && std::filesystem::is_directory(fallback, ec)) {
        resolved = fallback;
    } else if (!rootDir.empty()) {
        resolved = primary;
    } else {
        resolved = fallback;
    }

    std::scoped_lock lock(textureMutex);
    textureRootDir = std::move(resolved);
}

int InstallHooks() {
    Reset();
    ResolveMethods();

    static constexpr const char* kSetTextureArgs[] = {"UnityEngine.Texture"};
    const HookBridge::MethodHookSpec spec{
        "UnityEngine.CanvasRenderer.SetTexture",
        "UnityEngine.UIModule.dll",
        "UnityEngine",
        "CanvasRenderer",
        "SetTexture",
        1,
        kSetTextureArgs,
        reinterpret_cast<void*>(&CanvasRenderer_SetTexture_Hook),
        reinterpret_cast<void**>(&canvasRendererSetTextureOrig),
    };
    return (HookBridge::RegisterMethodHook(spec) == GKM_PLUGIN_OK) ? 1 : 0;
}

uint32_t GetReplacedTextureCount() noexcept {
    return replacedTextureCount.load(std::memory_order_relaxed);
}

void ClearCaches() noexcept {
    std::scoped_lock lock(textureMutex);
    appliedRefreshRevision = refreshRevision.load(std::memory_order_acquire);
    ReleaseCachesLocked();
}

void RequestRefresh() noexcept {
    refreshRevision.fetch_add(1, std::memory_order_release);
}

void Reset() noexcept {
    canvasRendererSetTextureOrig = nullptr;
    methods = {};
    std::scoped_lock lock(textureMutex);
    appliedRefreshRevision = refreshRevision.load(std::memory_order_acquire);
    ReleaseCachesLocked();
}

} // namespace GkmLocalization::MirrorHooks::Texture

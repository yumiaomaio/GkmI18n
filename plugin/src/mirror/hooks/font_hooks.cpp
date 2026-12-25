/**
 * @file font_hooks.cpp
 * @brief Mirror of upstream Hook.cpp font replacement and AtlasBatch glyph upload batching.
 *
 * Key Mechanisms:
 * - AssetBundle Font Replacement: Loads local-files/gakumasassets and extracts
 *   assets/fonts/gkamszhfontmix.otf into a GC-rooted UnityEngine.Font handle.
 * - AtlasBatch Upload Deferral: Defers FontEngine texture uploads during TMP_UpdateManager.DoRebuilds
 *   and flushes each dirty atlas page once at pass end.
 * - Exception-Safe Guards: Uses POD __try/__finally helpers around batching and
 *   SetTextureUploadMode(false -> true) so exceptions never leave global state stuck.
 * - Backoff & Per-Asset Tracking: Stops retrying missing/corrupt gakumasassets bundles until
 *   Reload/Reset, and tracks ignored/spilled atlas pages per font asset under a mutex.
 */

#include "mirror/hooks/font_hooks.hpp"

#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"
#include "shell/host/runtime.hpp"
#include "shell/host/text_util.hpp"

#include <cstdint>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace GkmLocalization::MirrorHooks::Font {
namespace {

using Il2Cpp::Il2CppArray;
using Il2Cpp::Il2CppClass;
using Il2Cpp::Il2CppGcHandle;
using Il2Cpp::Il2CppObject;
using Il2Cpp::Il2CppString;
using Il2Cpp::MethodInfo;

using DoRebuildsFn = void (*)(void*, const MethodInfo*);
using TryAddCharFn = bool (*)(void*, uint32_t, void**, const MethodInfo*);

DoRebuildsFn doRebuildsOrig = nullptr;
TryAddCharFn tryAddCharOrig = nullptr;

constexpr std::string_view kBundleFileName = "gakumasassets";
constexpr std::string_view kFontAssetPath = "assets/fonts/gkamszhfontmix.otf";
constexpr int32_t kAtlasDimension = 4096;
constexpr int32_t kAtlasPopulationModeDynamic = 1;

struct FontAssetState {
    int32_t fontAssetInstanceId = 0;
    int32_t sourceFontInstanceId = 0;
    bool ignored = false;
    int32_t reportedAtlasPages = 1;
};

struct CachedMethods {
    const MethodInfo* isNativeObjectAlive = nullptr;
    const MethodInfo* getInstanceId = nullptr;
    const MethodInfo* objectGetName = nullptr;

    const MethodInfo* loadFromFileAsync = nullptr;
    const MethodInfo* getAssetBundle = nullptr;
    const MethodInfo* getAllAssetNames = nullptr;
    const MethodInfo* loadAssetInternal = nullptr;
    Il2CppClass* fontClass = nullptr;
    Il2CppObject* fontSystemType = nullptr;

    const MethodInfo* getFont = nullptr;
    const MethodInfo* setFont = nullptr;
    const MethodInfo* setSourceFontFile = nullptr;
    const MethodInfo* setAtlasPopulationMode = nullptr;
    const MethodInfo* setIsMultiAtlasEnabled = nullptr;
    const MethodInfo* clearFontAssetData = nullptr;
    const MethodInfo* getAtlasWidth = nullptr;
    const MethodInfo* setAtlasWidth = nullptr;
    const MethodInfo* setAtlasHeight = nullptr;
    const MethodInfo* getAtlasTextureCount = nullptr;
    const MethodInfo* getAtlasTextures = nullptr;
    const MethodInfo* getGlyphTable = nullptr;
    const MethodInfo* onFontPropertyChanged = nullptr;

    const MethodInfo* setTextureUploadMode = nullptr;
    const MethodInfo* textureApply = nullptr;
};

std::mutex fontStateMutex;
std::filesystem::path configuredLocalFilesDir;
std::unordered_map<void*, FontAssetState> fontAssetStates;
std::unordered_set<std::string, TextUtil::TransparentStringHash, TextUtil::TransparentStringEqual> bundleAssetNames;
Il2CppGcHandle bundleHandle = 0;
Il2CppGcHandle replaceFontHandle = 0;
// LOCAL PATCH: Once-flag / failure backoff avoids spamming LoadFromFileAsync on missing/corrupt bundle.
bool bundleLoadAttempted = false;
bool bundleLoadFailed = false;
bool fontAssetLoadFailed = false;

CachedMethods methods{};
bool atlasBatchAvailable = false;

thread_local bool atlasBatching = false;
thread_local std::unordered_map<int32_t, Il2CppGcHandle> dirtyTextures;

// LOCAL PATCH: Use CallStatic<bool> for UnityEngine.Object.IsNativeObjectAlive (not CallInstance).
bool IsNativeObjectAlive(void* obj) noexcept {
    if (!obj || !methods.isNativeObjectAlive || !Il2Cpp::MethodPointer(methods.isNativeObjectAlive)) {
        return obj != nullptr;
    }
    return Il2Cpp::CallStatic<bool>(methods.isNativeObjectAlive, obj);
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

void ResolveMethods() {
    methods = {};
    const auto& api = Il2Cpp::GetApi();

    if (Il2CppClass* objectClass = Il2Cpp::FindClass("UnityEngine.CoreModule.dll", "UnityEngine", "Object")) {
        static constexpr const char* kObjArg[] = {"UnityEngine.Object"};
        methods.isNativeObjectAlive = Il2Cpp::FindMethod(objectClass, "IsNativeObjectAlive", 1, kObjArg);
        if (!methods.isNativeObjectAlive) {
            methods.isNativeObjectAlive = Il2Cpp::FindMethod(objectClass, "IsNativeObjectAlive", 1);
        }
        methods.getInstanceId = Il2Cpp::FindMethod(objectClass, "GetInstanceID", 0);
        methods.objectGetName = Il2Cpp::FindMethod(objectClass, "get_name", 0);
    }

    if (Il2CppClass* bundleClass = Il2Cpp::FindClass("UnityEngine.AssetBundleModule.dll", "UnityEngine", "AssetBundle")) {
        static constexpr const char* kStrArg[] = {"System.String"};
        methods.loadFromFileAsync = Il2Cpp::FindMethod(bundleClass, "LoadFromFileAsync", 1, kStrArg);
        if (!methods.loadFromFileAsync) {
            methods.loadFromFileAsync = Il2Cpp::FindMethod(bundleClass, "LoadFromFileAsync", 1);
        }
        methods.getAllAssetNames = Il2Cpp::FindMethod(bundleClass, "GetAllAssetNames", 0);
        static constexpr const char* kLoadAssetArgs[] = {"System.String", "System.Type"};
        methods.loadAssetInternal = Il2Cpp::FindMethod(bundleClass, "LoadAsset_Internal", 2, kLoadAssetArgs);
        if (!methods.loadAssetInternal) {
            methods.loadAssetInternal = Il2Cpp::FindMethod(bundleClass, "LoadAsset_Internal", 2);
        }
    }

    if (Il2CppClass* reqClass = Il2Cpp::FindClass("UnityEngine.AssetBundleModule.dll", "UnityEngine", "AssetBundleCreateRequest")) {
        methods.getAssetBundle = Il2Cpp::FindMethod(reqClass, "get_assetBundle", 0);
    }

    methods.fontClass = Il2Cpp::FindClass("UnityEngine.TextRenderingModule.dll", "UnityEngine", "Font");
    if (methods.fontClass && api.class_get_type && api.type_get_object) {
        if (const Il2Cpp::Il2CppType* fontType = api.class_get_type(methods.fontClass)) {
            methods.fontSystemType = api.type_get_object(fontType);
        }
    }

    if (Il2CppClass* tmpTextClass = Il2Cpp::FindClass("Unity.TextMeshPro.dll", "TMPro", "TMP_Text")) {
        methods.getFont = Il2Cpp::FindMethod(tmpTextClass, "get_font", 0);
        methods.setFont = Il2Cpp::FindMethod(tmpTextClass, "set_font", 1);
    }

    if (Il2CppClass* fontAssetClass = Il2Cpp::FindClass("Unity.TextMeshPro.dll", "TMPro", "TMP_FontAsset")) {
        methods.setSourceFontFile = Il2Cpp::FindMethod(fontAssetClass, "set_sourceFontFile", 1);
        static constexpr const char* kPopModeArg[] = {"TMPro.AtlasPopulationMode"};
        methods.setAtlasPopulationMode = Il2Cpp::FindMethod(fontAssetClass, "set_atlasPopulationMode", 1, kPopModeArg);
        if (!methods.setAtlasPopulationMode) {
            methods.setAtlasPopulationMode = Il2Cpp::FindMethod(fontAssetClass, "set_atlasPopulationMode", 1);
        }
        static constexpr const char* kBoolArg[] = {"System.Boolean"};
        methods.setIsMultiAtlasEnabled = Il2Cpp::FindMethod(fontAssetClass, "set_isMultiAtlasTexturesEnabled", 1, kBoolArg);
        methods.clearFontAssetData = Il2Cpp::FindMethod(fontAssetClass, "ClearFontAssetData", 1, kBoolArg);
        methods.getAtlasWidth = Il2Cpp::FindMethod(fontAssetClass, "get_atlasWidth", 0);
        static constexpr const char* kIntArg[] = {"System.Int32"};
        methods.setAtlasWidth = Il2Cpp::FindMethod(fontAssetClass, "set_atlasWidth", 1, kIntArg);
        methods.setAtlasHeight = Il2Cpp::FindMethod(fontAssetClass, "set_atlasHeight", 1, kIntArg);
        methods.getAtlasTextureCount = Il2Cpp::FindMethod(fontAssetClass, "get_atlasTextureCount", 0);
        methods.getAtlasTextures = Il2Cpp::FindMethod(fontAssetClass, "get_atlasTextures", 0);
        methods.getGlyphTable = Il2Cpp::FindMethod(fontAssetClass, "get_glyphTable", 0);
    }

    if (Il2CppClass* eventMgrClass = Il2Cpp::FindClass("Unity.TextMeshPro.dll", "TMPro", "TMPro_EventManager")) {
        static constexpr const char* kChangedArgs[] = {"System.Boolean", "UnityEngine.Object"};
        methods.onFontPropertyChanged = Il2Cpp::FindMethod(eventMgrClass, "ON_FONT_PROPERTY_CHANGED", 2, kChangedArgs);
        if (!methods.onFontPropertyChanged) {
            methods.onFontPropertyChanged = Il2Cpp::FindMethod(eventMgrClass, "ON_FONT_PROPERTY_CHANGED", 2);
        }
    }

    if (Il2CppClass* fontEngineClass = Il2Cpp::FindClass(
            "UnityEngine.TextCoreFontEngineModule.dll", "UnityEngine.TextCore.LowLevel", "FontEngine")) {
        static constexpr const char* kBoolArg[] = {"System.Boolean"};
        methods.setTextureUploadMode = Il2Cpp::FindMethod(fontEngineClass, "SetTextureUploadMode", 1, kBoolArg);
    }

    if (Il2CppClass* tex2DClass = Il2Cpp::FindClass("UnityEngine.CoreModule.dll", "UnityEngine", "Texture2D")) {
        static constexpr const char* kBoolBoolArgs[] = {"System.Boolean", "System.Boolean"};
        methods.textureApply = Il2Cpp::FindMethod(tex2DClass, "Apply", 2, kBoolBoolArgs);
    }
}

bool HasAtlasBatchMethods() noexcept {
    return Il2Cpp::MethodPointer(methods.setTextureUploadMode) != nullptr
        && Il2Cpp::MethodPointer(methods.textureApply) != nullptr
        && Il2Cpp::MethodPointer(methods.getInstanceId) != nullptr
        && Il2Cpp::MethodPointer(methods.getAtlasTextures) != nullptr
        && Il2Cpp::MethodPointer(methods.getAtlasTextureCount) != nullptr
        && Il2Cpp::MethodPointer(methods.getGlyphTable) != nullptr;
}

bool HasUpdateFontMethods() noexcept {
    return Il2Cpp::MethodPointer(methods.getFont) != nullptr
        && Il2Cpp::MethodPointer(methods.setFont) != nullptr
        && Il2Cpp::MethodPointer(methods.objectGetName) != nullptr
        && Il2Cpp::MethodPointer(methods.setSourceFontFile) != nullptr
        && Il2Cpp::MethodPointer(methods.setAtlasPopulationMode) != nullptr
        && Il2Cpp::MethodPointer(methods.setIsMultiAtlasEnabled) != nullptr
        && Il2Cpp::MethodPointer(methods.clearFontAssetData) != nullptr
        && Il2Cpp::MethodPointer(methods.getAtlasWidth) != nullptr
        && Il2Cpp::MethodPointer(methods.setAtlasWidth) != nullptr
        && Il2Cpp::MethodPointer(methods.setAtlasHeight) != nullptr
        && Il2Cpp::MethodPointer(methods.getAtlasTextureCount) != nullptr
        && Il2Cpp::MethodPointer(methods.getInstanceId) != nullptr
        && Il2Cpp::MethodPointer(methods.onFontPropertyChanged) != nullptr;
}

void FlushDirtyAtlases() noexcept {
    std::unordered_map<int32_t, Il2CppGcHandle> pending;
    pending.swap(dirtyTextures);
    for (const auto& [id, handle] : pending) {
        try {
            void* texture = GetHandleTarget(handle);
            if (texture && IsNativeObjectAlive(texture)
                && Il2Cpp::CallInstance<int32_t>(methods.getInstanceId, texture) == id) {
                Il2Cpp::CallInstance<void>(methods.textureApply, texture, false, false);
            }
        } catch (...) {
        }
        Il2CppGcHandle copy = handle;
        ReleaseHandle(copy);
    }
}

void EndAtlasBatchPass() noexcept {
    atlasBatching = false;
    FlushDirtyAtlases();
}

void RestoreTextureUploadMode() noexcept {
    if (methods.setTextureUploadMode && Il2Cpp::MethodPointer(methods.setTextureUploadMode)) {
        Il2Cpp::CallStatic<void>(methods.setTextureUploadMode, true);
    }
}

// LOCAL PATCH: POD-only __try/__finally helpers guarantee cleanup on both C++ and SEH exceptions.
struct RebuildCallCtx {
    void* self;
    const MethodInfo* method;
};

void InvokeDoRebuildsSeh(RebuildCallCtx* ctx) {
    __try {
        doRebuildsOrig(ctx->self, ctx->method);
    } __finally {
        EndAtlasBatchPass();
    }
}

struct TryAddCallCtx {
    void* asset;
    uint32_t unicode;
    void** character;
    const MethodInfo* method;
    bool result;
};

void InvokeTryAddWithUploadModeSeh(TryAddCallCtx* ctx) {
    __try {
        Il2Cpp::CallStatic<void>(methods.setTextureUploadMode, false);
        ctx->result = tryAddCharOrig(ctx->asset, ctx->unicode, ctx->character, ctx->method);
    } __finally {
        RestoreTextureUploadMode();
    }
}

int32_t ReadListSize(Il2CppObject* listObj) noexcept {
    if (!listObj) {
        return -1;
    }
    const auto& api = Il2Cpp::GetApi();
    Il2CppClass* klass = api.object_get_class ? api.object_get_class(listObj) : listObj->klass;
    if (!klass) {
        return -1;
    }
    const size_t sizeOffset = Il2Cpp::FieldOffset(klass, "_size");
    if (sizeOffset != 0) {
        int32_t count = 0;
        std::memcpy(&count, reinterpret_cast<const uint8_t*>(listObj) + sizeOffset, sizeof(count));
        return count;
    }
    if (const MethodInfo* getCount = Il2Cpp::FindMethod(klass, "get_Count", 0)) {
        if (Il2Cpp::MethodPointer(getCount)) {
            return Il2Cpp::CallInstance<int32_t>(getCount, listObj);
        }
    }
    return -1;
}

void TMP_UpdateManager_DoRebuilds_Hook(void* self, const MethodInfo* method) {
    if (!doRebuildsOrig) {
        return;
    }
    if (!atlasBatchAvailable || atlasBatching || !Config::IsEnabled() || !Config::ReplaceFont()) {
        doRebuildsOrig(self, method);
        return;
    }
    atlasBatching = true;
    RebuildCallCtx ctx{self, method};
    try {
        InvokeDoRebuildsSeh(&ctx);
    } catch (...) {
    }
}

bool TMP_FontAsset_TryAddCharacterInternal_Hook(
    void* asset,
    uint32_t unicode,
    void** character,
    const MethodInfo* method
) {
    if (!tryAddCharOrig) {
        return false;
    }
    if (!atlasBatchAvailable || !atlasBatching || !asset) {
        return tryAddCharOrig(asset, unicode, character, method);
    }
    try {
        int32_t expectedInstanceId = 0;
        bool tracked = false;
        {
            std::scoped_lock lock(fontStateMutex);
            if (const auto it = fontAssetStates.find(asset);
                it != fontAssetStates.end() && !it->second.ignored) {
                expectedInstanceId = it->second.fontAssetInstanceId;
                tracked = true;
            }
        }
        if (!tracked || Il2Cpp::CallInstance<int32_t>(methods.getInstanceId, asset) != expectedInstanceId) {
            return tryAddCharOrig(asset, unicode, character, method);
        }

        auto* glyphList = Il2Cpp::CallInstance<Il2CppObject*>(methods.getGlyphTable, asset);
        if (!glyphList) {
            return tryAddCharOrig(asset, unicode, character, method);
        }
        const int32_t before = ReadListSize(glyphList);

        TryAddCallCtx ctx{asset, unicode, character, method, false};
        InvokeTryAddWithUploadModeSeh(&ctx);
        if (!ctx.result) {
            return false;
        }

        glyphList = Il2Cpp::CallInstance<Il2CppObject*>(methods.getGlyphTable, asset);
        if (before >= 0 && glyphList && ReadListSize(glyphList) <= before) {
            return true;
        }

        const int32_t pageCount = Il2Cpp::CallInstance<int32_t>(methods.getAtlasTextureCount, asset);
        auto* atlasArray = Il2Cpp::CallInstance<Il2CppArray*>(methods.getAtlasTextures, asset);
        if (!atlasArray || pageCount < 1 || static_cast<uintptr_t>(pageCount) > atlasArray->maxLength) {
            return true;
        }
        void* texture = atlasArray->vector[pageCount - 1];
        if (!texture) {
            return true;
        }
        const int32_t texId = Il2Cpp::CallInstance<int32_t>(methods.getInstanceId, texture);
        if (!dirtyTextures.contains(texId)) {
            const Il2CppGcHandle handle = NewHandle(texture);
            if (handle) {
                dirtyTextures.emplace(texId, handle);
            } else {
                Il2Cpp::CallInstance<void>(methods.textureApply, texture, false, false);
            }
        }
        return true;
    } catch (...) {
        return false;
    }
}

bool EnsureExtraBundleLoaded() {
    std::filesystem::path bundlePath;
    {
        std::scoped_lock lock(fontStateMutex);
        if (bundleHandle) {
            return true;
        }
        if (bundleLoadAttempted && bundleLoadFailed) {
            return false;
        }
        bundleLoadAttempted = true;
        if (configuredLocalFilesDir.empty()) {
            bundleLoadFailed = true;
            return false;
        }
        bundlePath = (configuredLocalFilesDir / kBundleFileName).lexically_normal();
    }

    if (!Il2Cpp::MethodPointer(methods.loadFromFileAsync)
        || !Il2Cpp::MethodPointer(methods.getAssetBundle)
        || !Il2Cpp::MethodPointer(methods.getAllAssetNames)) {
        std::scoped_lock lock(fontStateMutex);
        bundleLoadFailed = true;
        Runtime::LogRaw(GKM_PLUGIN_LOG_WARN, "Font AssetBundle APIs unavailable; font replacement disabled.");
        return false;
    }

    std::error_code ec;
    if (!std::filesystem::is_regular_file(bundlePath, ec)) {
        std::scoped_lock lock(fontStateMutex);
        bundleLoadFailed = true;
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "Font AssetBundle missing: '{}'.", bundlePath.string());
        return false;
    }

    Il2CppString* pathStr = Il2Cpp::NewStringWide(bundlePath.wstring());
    if (!pathStr) {
        std::scoped_lock lock(fontStateMutex);
        bundleLoadFailed = true;
        return false;
    }

    void* request = Il2Cpp::CallStatic<void*>(methods.loadFromFileAsync, pathStr);
    if (!request) {
        std::scoped_lock lock(fontStateMutex);
        bundleLoadFailed = true;
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "AssetBundle.LoadFromFileAsync returned null for '{}'.", bundlePath.string());
        return false;
    }

    void* bundle = Il2Cpp::CallInstance<void*>(methods.getAssetBundle, request);
    if (!bundle) {
        std::scoped_lock lock(fontStateMutex);
        bundleLoadFailed = true;
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "AssetBundleCreateRequest.get_assetBundle returned null for '{}'.", bundlePath.string());
        return false;
    }

    std::unordered_set<std::string, TextUtil::TransparentStringHash, TextUtil::TransparentStringEqual> names;
    if (auto* nameArray = Il2Cpp::CallInstance<Il2CppArray*>(methods.getAllAssetNames, bundle)) {
        const auto span = Il2Cpp::GetArraySpan<Il2CppString*>(nameArray);
        for (Il2CppString* entry : span) {
            if (!entry) {
                continue;
            }
            names.emplace(TextUtil::AsciiToLower(Il2Cpp::ManagedStringToUtf8(entry)));
        }
    }

    const Il2CppGcHandle newHandle = NewHandle(bundle);
    if (!newHandle) {
        std::scoped_lock lock(fontStateMutex);
        bundleLoadFailed = true;
        return false;
    }

    std::scoped_lock lock(fontStateMutex);
    ReleaseHandle(bundleHandle);
    bundleHandle = newHandle;
    bundleAssetNames = std::move(names);
    bundleLoadFailed = false;
    fontAssetLoadFailed = false;
    return true;
}

void* GetReplaceFont() {
    Il2CppGcHandle currentFontHandle = 0;
    {
        std::scoped_lock lock(fontStateMutex);
        currentFontHandle = replaceFontHandle;
    }
    if (currentFontHandle) {
        void* font = GetHandleTarget(currentFontHandle);
        if (IsNativeObjectAlive(font)) {
            return font;
        }
        std::scoped_lock lock(fontStateMutex);
        if (replaceFontHandle == currentFontHandle) {
            ReleaseHandle(replaceFontHandle);
        }
    }

    if (!EnsureExtraBundleLoaded()) {
        return nullptr;
    }

    Il2CppGcHandle currentBundleHandle = 0;
    bool hasFontAsset = false;
    {
        std::scoped_lock lock(fontStateMutex);
        if (fontAssetLoadFailed) {
            return nullptr;
        }
        currentBundleHandle = bundleHandle;
        hasFontAsset = bundleAssetNames.empty() || bundleAssetNames.contains(kFontAssetPath);
    }

    if (!currentBundleHandle || !hasFontAsset
        || !Il2Cpp::MethodPointer(methods.loadAssetInternal)
        || !methods.fontSystemType) {
        std::scoped_lock lock(fontStateMutex);
        fontAssetLoadFailed = true;
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "Replacement font '{}' not found in bundle.", kFontAssetPath);
        return nullptr;
    }

    void* bundle = GetHandleTarget(currentBundleHandle);
    if (!bundle) {
        return nullptr;
    }
    Il2CppString* assetPathStr = Il2Cpp::NewStringUtf8(kFontAssetPath);
    void* loadedFont = Il2Cpp::CallInstance<void*>(methods.loadAssetInternal, bundle, assetPathStr, methods.fontSystemType);
    if (!loadedFont) {
        std::scoped_lock lock(fontStateMutex);
        fontAssetLoadFailed = true;
        Runtime::Log(GKM_PLUGIN_LOG_WARN, "AssetBundle.LoadAsset_Internal failed for '{}'.", kFontAssetPath);
        return nullptr;
    }

    const Il2CppGcHandle newFontHandle = NewHandle(loadedFont);
    if (!newFontHandle) {
        return loadedFont;
    }
    std::scoped_lock lock(fontStateMutex);
    ReleaseHandle(replaceFontHandle);
    replaceFontHandle = newFontHandle;
    return loadedFont;
}

} // namespace

void SetLocalFilesDir(const std::filesystem::path& localFilesDir) {
    std::scoped_lock lock(fontStateMutex);
    configuredLocalFilesDir = localFilesDir;
}

void UpdateFont(void* tmpText) {
    if (!tmpText || !Config::IsEnabled() || !Config::ReplaceFont()) {
        return;
    }
    if (!HasUpdateFontMethods()) {
        return;
    }

    try {
        void* fontAsset = Il2Cpp::CallInstance<void*>(methods.getFont, tmpText);
        if (!fontAsset) {
            return;
        }

        const int32_t fontInstanceId = Il2Cpp::CallInstance<int32_t>(methods.getInstanceId, fontAsset);

        bool isNewAsset = true;
        bool ignored = false;
        int32_t prevSourceFontId = 0;
        {
            std::scoped_lock lock(fontStateMutex);
            if (const auto it = fontAssetStates.find(fontAsset);
                it != fontAssetStates.end() && it->second.fontAssetInstanceId == fontInstanceId) {
                isNewAsset = false;
                ignored = it->second.ignored;
                prevSourceFontId = it->second.sourceFontInstanceId;
            }
        }
        if (ignored) {
            return;
        }

        if (isNewAsset) {
            if (Il2CppString* nameObj = Il2Cpp::CallInstance<Il2CppString*>(methods.objectGetName, fontAsset)) {
                const std::string lowerName = TextUtil::AsciiToLower(Il2Cpp::ManagedStringToUtf8(nameObj));
                if (lowerName.find("campusalphanumeric") != std::string::npos) {
                    std::scoped_lock lock(fontStateMutex);
                    fontAssetStates.insert_or_assign(fontAsset, FontAssetState{fontInstanceId, 0, true, 1});
                    return;
                }
            }
        }

        void* newFont = GetReplaceFont();
        if (!newFont) {
            return;
        }

        const int32_t sourceFontInstanceId = Il2Cpp::CallInstance<int32_t>(methods.getInstanceId, newFont);
        const bool sourceFontReloaded = !isNewAsset && (prevSourceFontId != sourceFontInstanceId);
        if (isNewAsset || sourceFontReloaded) {
            {
                std::scoped_lock lock(fontStateMutex);
                int32_t reportedPages = 1;
                if (const auto it = fontAssetStates.find(fontAsset);
                    it != fontAssetStates.end() && !isNewAsset) {
                    reportedPages = it->second.reportedAtlasPages;
                }
                fontAssetStates.insert_or_assign(
                    fontAsset,
                    FontAssetState{fontInstanceId, sourceFontInstanceId, false, reportedPages}
                );
            }
            Il2Cpp::CallInstance<void>(methods.setSourceFontFile, fontAsset, newFont);
        }

        if (isNewAsset) {
            Il2Cpp::CallInstance<void>(methods.setAtlasPopulationMode, fontAsset, kAtlasPopulationModeDynamic);
            Il2Cpp::CallInstance<void>(methods.setIsMultiAtlasEnabled, fontAsset, true);
            if (Il2Cpp::CallInstance<int32_t>(methods.getAtlasWidth, fontAsset) < kAtlasDimension) {
                Il2Cpp::CallInstance<void>(methods.setAtlasWidth, fontAsset, kAtlasDimension);
                Il2Cpp::CallInstance<void>(methods.setAtlasHeight, fontAsset, kAtlasDimension);
            }
            Il2Cpp::CallInstance<void>(methods.clearFontAssetData, fontAsset, false);
            Il2Cpp::CallStatic<void>(methods.onFontPropertyChanged, true, fontAsset);
        }

        const int32_t atlasPages = Il2Cpp::CallInstance<int32_t>(methods.getAtlasTextureCount, fontAsset);
        bool shouldReportSpill = false;
        {
            std::scoped_lock lock(fontStateMutex);
            if (const auto it = fontAssetStates.find(fontAsset); it != fontAssetStates.end()) {
                if (atlasPages > it->second.reportedAtlasPages) {
                    it->second.reportedAtlasPages = atlasPages;
                    shouldReportSpill = true;
                }
            }
        }
        if (shouldReportSpill) {
            Il2CppString* assetNameObj = Il2Cpp::CallInstance<Il2CppString*>(methods.objectGetName, fontAsset);
            const std::string assetName = assetNameObj ? Il2Cpp::ManagedStringToUtf8(assetNameObj) : "?";
            Runtime::Log(
                GKM_PLUGIN_LOG_ERROR,
                "Font atlas spilled to page {} on [{}] - stylized text may drop characters.",
                atlasPages - 1,
                assetName
            );
        }

        if (isNewAsset || sourceFontReloaded) {
            Il2Cpp::CallInstance<void>(methods.setFont, tmpText, fontAsset);
        }
    } catch (...) {
    }
}

int InstallHooks() {
    Reset();
    ResolveMethods();

    int installed = 0;
    if (!Config::ReplaceFont() || !HasAtlasBatchMethods()) {
        return 0;
    }

    const HookBridge::MethodHookSpec rebuildSpec{
        "TMPro.TMP_UpdateManager.DoRebuilds",
        "Unity.TextMeshPro.dll",
        "TMPro",
        "TMP_UpdateManager",
        "DoRebuilds",
        0,
        nullptr,
        reinterpret_cast<void*>(&TMP_UpdateManager_DoRebuilds_Hook),
        reinterpret_cast<void**>(&doRebuildsOrig),
    };
    if (HookBridge::RegisterMethodHook(rebuildSpec) == GKM_PLUGIN_OK) {
        ++installed;
    }

    static constexpr const char* kTryAddArgs[] = {"*", "*"};
    const HookBridge::MethodHookSpec tryAddSpec{
        "TMPro.TMP_FontAsset.TryAddCharacterInternal",
        "Unity.TextMeshPro.dll",
        "TMPro",
        "TMP_FontAsset",
        "TryAddCharacterInternal",
        2,
        kTryAddArgs,
        reinterpret_cast<void*>(&TMP_FontAsset_TryAddCharacterInternal_Hook),
        reinterpret_cast<void**>(&tryAddCharOrig),
    };
    if (HookBridge::RegisterMethodHook(tryAddSpec) == GKM_PLUGIN_OK) {
        ++installed;
    }

    atlasBatchAvailable = (doRebuildsOrig != nullptr && tryAddCharOrig != nullptr);
    return installed;
}

void ResetBackoff() noexcept {
    std::scoped_lock lock(fontStateMutex);
    bundleLoadAttempted = false;
    bundleLoadFailed = false;
    fontAssetLoadFailed = false;
}

void Reset() noexcept {
    EndAtlasBatchPass();
    doRebuildsOrig = nullptr;
    tryAddCharOrig = nullptr;
    atlasBatchAvailable = false;
    methods = {};
    {
        std::scoped_lock lock(fontStateMutex);
        ReleaseHandle(replaceFontHandle);
        ReleaseHandle(bundleHandle);
        bundleAssetNames.clear();
        fontAssetStates.clear();
        bundleLoadAttempted = false;
        bundleLoadFailed = false;
        fontAssetLoadFailed = false;
    }
}

} // namespace GkmLocalization::MirrorHooks::Font

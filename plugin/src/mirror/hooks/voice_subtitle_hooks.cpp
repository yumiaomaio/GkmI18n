// Mirror of upstream gkms-localify-dmm v3.6.6 HomeVoiceSubtitle.hpp + VoiceScreens.inl.
// LOCAL PATCH: Uses injectable GkmLocalization::Il2Cpp::GetApi(), HookBridge,
//              Config lock-free bitmask, EngineLog, clearable metadata cache,
//              and Shutdown() cleanup without leaking GCHandles.

#include "mirror/hooks/voice_subtitle_hooks.hpp"

#include "mirror/engine/engine_log.hpp"
#include "mirror/engine/home_voice_bubble_png.hpp"
#include "mirror/engine/voice_bubble_layout.hpp"
#include "mirror/engine/voice_subtitle.hpp"
#include "mirror/engine/vfs.hpp"
#include "shell/host/config.hpp"
#include "shell/host/hook_bridge.hpp"
#include "shell/il2cpp/api.hpp"
#include "shell/il2cpp/managed.hpp"

#include <windows.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <initializer_list>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>

namespace GkmLocalization::MirrorHooks::VoiceSubtitle {
namespace {

namespace engine_log = GakumasLocal::EngineLog;
namespace vs = GakumasLocal::VoiceSubtitle;
namespace Layout = GakumasLocal::VoiceSubtitle::Layout;

using Page = Layout::Page;
using Rect = Layout::Rect;
using Clock = std::chrono::steady_clock;

using Il2Cpp::FieldInfo;
using Il2Cpp::Il2CppArray;
using Il2Cpp::Il2CppClass;
using Il2Cpp::Il2CppException;
using Il2Cpp::Il2CppGcHandle;
using Il2Cpp::Il2CppObject;
using Il2Cpp::Il2CppString;
using Il2Cpp::Il2CppType;
using Il2Cpp::MethodInfo;

struct V2 { float x, y; };
struct V3 { float x, y, z; };
struct Color { float r, g, b, a; };

constexpr int kHomeSlot = 2;

unsigned long CurrentThreadIdValue() noexcept {
    return static_cast<unsigned long>(GetCurrentThreadId());
}

// LOCAL PATCH: Bounded, per-transition/per-key diagnostic logging so silent
// catch/drop/layout paths never spam the log while surfacing every distinct
// screen failure across a session (instead of a single global 1-shot).
constexpr size_t kMaxDiagLogs = 12;
constexpr size_t kMaxMinorDiagLogs = 6;

const char* PageName(Page page) noexcept {
    switch (page) {
        case Page::Home: return "Home";
        case Page::Dearness: return "Dearness";
        case Page::Costume: return "Costume";
        case Page::Schedule: return "Schedule";
        case Page::Login: return "Login";
        case Page::Other:
        default: return "Other";
    }
}

struct Diagnostics {
    std::atomic<bool> warnActorLateUpdate{false};
    std::atomic<bool> warnQualityUpdate{false};
    std::atomic<bool> warnScheduleTap{false};
    std::atomic<bool> warnViewInit{false};
    std::atomic<bool> warnPageToggle{false};
    std::atomic<bool> warnLeavePage{false};
    std::atomic<bool> warnFreeLook{false};
    std::atomic<bool> warnPlayed{false};
    std::atomic<bool> warnRequestStop{false};
    std::atomic<bool> warnNativeDialogue{false};
    std::atomic<bool> infoBindLayoutMissing{false};
    std::atomic<bool> warnScreenLookup{false};

    std::atomic<size_t> missingCueCount{0};
    std::atomic<size_t> playedWithoutPlayerCount{0};
    std::atomic<size_t> dropDisabledCount{0};
    std::atomic<size_t> dropUnmatchedCount{0};
    std::atomic<size_t> notCurrentCount{0};
    std::atomic<size_t> arrangeFailCount{0};
    std::atomic<size_t> homePosFailCount{0};
    std::atomic<size_t> detachCount{0};
    std::atomic<size_t> screenDisplayedCount{0};
    std::atomic<size_t> homeDisplayedCount{0};
    std::atomic<size_t> builtScenesMask{0};

    std::mutex keyMutex;
    std::set<std::string> seenKeys;

    void Reset() noexcept {
        warnActorLateUpdate.store(false, std::memory_order_relaxed);
        warnQualityUpdate.store(false, std::memory_order_relaxed);
        warnScheduleTap.store(false, std::memory_order_relaxed);
        warnViewInit.store(false, std::memory_order_relaxed);
        warnPageToggle.store(false, std::memory_order_relaxed);
        warnLeavePage.store(false, std::memory_order_relaxed);
        warnFreeLook.store(false, std::memory_order_relaxed);
        warnPlayed.store(false, std::memory_order_relaxed);
        warnRequestStop.store(false, std::memory_order_relaxed);
        warnNativeDialogue.store(false, std::memory_order_relaxed);
        infoBindLayoutMissing.store(false, std::memory_order_relaxed);
        warnScreenLookup.store(false, std::memory_order_relaxed);

        missingCueCount.store(0, std::memory_order_relaxed);
        playedWithoutPlayerCount.store(0, std::memory_order_relaxed);
        dropDisabledCount.store(0, std::memory_order_relaxed);
        dropUnmatchedCount.store(0, std::memory_order_relaxed);
        notCurrentCount.store(0, std::memory_order_relaxed);
        arrangeFailCount.store(0, std::memory_order_relaxed);
        homePosFailCount.store(0, std::memory_order_relaxed);
        detachCount.store(0, std::memory_order_relaxed);
        screenDisplayedCount.store(0, std::memory_order_relaxed);
        homeDisplayedCount.store(0, std::memory_order_relaxed);
        builtScenesMask.store(0, std::memory_order_relaxed);

        std::scoped_lock lock(keyMutex);
        seenKeys.clear();
    }
};

Diagnostics& Diag() noexcept {
    static Diagnostics diag;
    return diag;
}

bool ShouldLogKey(std::atomic<size_t>& counter, size_t maxCount, const std::string& key) {
    if (counter.load(std::memory_order_relaxed) >= maxCount) {
        return false;
    }
    auto& diag = Diag();
    {
        std::scoped_lock lock(diag.keyMutex);
        if (!diag.seenKeys.insert(key).second) {
            return false;
        }
    }
    return counter.fetch_add(1, std::memory_order_relaxed) < maxCount;
}

void WarnOnce(std::atomic<bool>& flag, std::string_view site, std::string_view detail) noexcept {
    if (!flag.exchange(true, std::memory_order_relaxed)) {
        try {
            engine_log::WarnFmt("[HomeVoice] {}: {}", site, detail);
        } catch (...) {
        }
    }
}

void InfoOnce(std::atomic<bool>& flag, std::string_view detail) noexcept {
    if (!flag.exchange(true, std::memory_order_relaxed)) {
        try {
            engine_log::InfoFmt("[HomeVoice] {}", detail);
        } catch (...) {
        }
    }
}

void InfoBuiltScene(Page page) noexcept {
    const size_t bit = size_t{1} << static_cast<size_t>(page);
    if ((Diag().builtScenesMask.fetch_or(bit, std::memory_order_relaxed) & bit) == 0) {
        try {
            engine_log::InfoFmt("[HomeVoice] bubble UI built successfully page={}", PageName(page));
        } catch (...) {
        }
    }
}

// LOCAL PATCH: Connects Layout::Enabled to GkmLocalization::Config lock-free bitmask.
bool IsPageEnabled(Page page) noexcept {
    if (!Config::IsEnabled() || !Config::BubbleSubtitles()) {
        return false;
    }
    switch (page) {
        case Page::Home: return Config::BubbleHome();
        case Page::Dearness: return Config::BubbleDearness();
        case Page::Costume: return Config::BubbleCostume();
        case Page::Schedule: return Config::BubbleSchedule();
        case Page::Login: return Config::BubbleLogin();
        default: return false;
    }
}

// LOCAL PATCH: Unity 6 pointer-sized GCHandle wrapper using injectable Il2Cpp::GetApi().
class GcRef {
public:
    GcRef() = default;
    GcRef(const GcRef&) = delete;
    GcRef& operator=(const GcRef&) = delete;
    GcRef(GcRef&& other) noexcept : handle(std::exchange(other.handle, 0)) {}
    GcRef& operator=(GcRef&& other) noexcept {
        if (this != &other) {
            std::swap(handle, other.handle);
        }
        return *this;
    }
    ~GcRef() { Set(nullptr); }

    [[nodiscard]] void* Get() const noexcept {
        const auto& api = Il2Cpp::GetApi();
        return (handle && api.gchandle_get_target) ? api.gchandle_get_target(handle) : nullptr;
    }

    void Set(void* object = nullptr) noexcept {
        const auto& api = Il2Cpp::GetApi();
        if (object && handle && Get() == object) {
            return;
        }
        const Il2CppGcHandle next = (object && api.gchandle_new)
            ? api.gchandle_new(static_cast<Il2CppObject*>(object), false)
            : 0;
        if (handle && api.gchandle_free) {
            api.gchandle_free(handle);
        }
        handle = next;
    }

private:
    Il2CppGcHandle handle = 0;
};

// LOCAL PATCH: Clearable metadata cache avoids dangling pointers across Shutdown()/Reset() in tests.
struct MetadataCache {
    std::map<std::tuple<Il2CppClass*, std::string, size_t>, const MethodInfo*> methods;
    const MethodInfo* isAlive = nullptr;
    const MethodInfo* addComponent = nullptr;
    const MethodInfo* getComponent = nullptr;
    const MethodInfo* findObjectsOfType = nullptr;
    const MethodInfo* toLocalPoint = nullptr;
    const MethodInfo* toScreenPoint = nullptr;
    const MethodInfo* sceneInstance = nullptr;
    const MethodInfo* screenWidth = nullptr;
    const MethodInfo* screenHeight = nullptr;
    Il2CppClass* canvasClass = nullptr;
    Il2CppClass* levelClass = nullptr;
    Il2CppClass* headerClass = nullptr;
    Il2CppClass* rectUtilityClass = nullptr;

    void Clear() noexcept {
        *this = MetadataCache{};
    }
};

MetadataCache metaCache;

Il2CppClass* FindClassRequired(const char* assembly, const char* ns, const char* name) {
    Il2CppClass* klass = Il2Cpp::FindClass(assembly, ns, name);
    if (!klass) {
        throw std::runtime_error(std::string("class missing: ") + ns + "." + name);
    }
    return klass;
}

Il2CppClass* Core(const char* name) {
    return FindClassRequired("UnityEngine.CoreModule.dll", "UnityEngine", name);
}

Il2CppClass* Ui(const char* name) {
    return FindClassRequired("UnityEngine.UI.dll", "UnityEngine.UI", name);
}

Il2CppClass* ObjectClass(void* obj) {
    if (!obj) {
        throw std::runtime_error("null managed object");
    }
    const auto& api = Il2Cpp::GetApi();
    auto* object = static_cast<Il2CppObject*>(obj);
    Il2CppClass* klass = api.object_get_class ? api.object_get_class(object) : object->klass;
    if (!klass) {
        throw std::runtime_error("missing managed object class");
    }
    return klass;
}

const MethodInfo* FindMethodInHierarchy(Il2CppClass* klass, const char* name, int count) {
    const auto& api = Il2Cpp::GetApi();
    for (Il2CppClass* current = klass; current; current = api.class_get_parent ? api.class_get_parent(current) : nullptr) {
        if (const MethodInfo* method = Il2Cpp::FindMethod(current, name, count)) {
            return method;
        }
        if (api.class_get_method_from_name) {
            if (const MethodInfo* method = api.class_get_method_from_name(current, name, count)) {
                return method;
            }
        }
    }
    throw std::runtime_error(std::string("method missing: ") + name + "/" + std::to_string(count));
}

const MethodInfo* TypeArgumentMethod(Il2CppClass* klass, const char* name) {
    const auto& api = Il2Cpp::GetApi();
    void* iter = nullptr;
    while (const MethodInfo* method = api.class_get_methods(klass, &iter)) {
        const char* mname = api.method_get_name(method);
        if (!mname || std::string_view(mname) != name || api.method_get_param_count(method) != 1) {
            continue;
        }
        const Il2CppType* param = api.method_get_param(method, 0);
        char* rawTypeName = api.type_get_name(param);
        const bool matches = rawTypeName && std::string_view(rawTypeName) == "System.Type";
        if (rawTypeName && api.free_mem) {
            api.free_mem(rawTypeName);
        }
        if (matches) {
            return method;
        }
    }
    throw std::runtime_error(std::string("method missing: ") + name + "(System.Type)");
}

const MethodInfo* Overload(Il2CppClass* klass, const char* name, std::initializer_list<const char*> types) {
    const auto& api = Il2Cpp::GetApi();
    for (Il2CppClass* current = klass; current; current = api.class_get_parent ? api.class_get_parent(current) : nullptr) {
        void* iter = nullptr;
        while (const MethodInfo* method = api.class_get_methods(current, &iter)) {
            const char* mname = api.method_get_name(method);
            if (!mname || std::string_view(mname) != name ||
                api.method_get_param_count(method) != static_cast<uint32_t>(types.size()) ||
                (api.method_is_generic && api.method_is_generic(method))) {
                continue;
            }
            bool matches = true;
            uint32_t index = 0;
            for (const char* expected : types) {
                const Il2CppType* param = api.method_get_param(method, index++);
                char* rawTypeName = api.type_get_name(param);
                matches = matches && rawTypeName && std::string_view(rawTypeName) == expected;
                if (rawTypeName && api.free_mem) {
                    api.free_mem(rawTypeName);
                }
            }
            if (matches) {
                return method;
            }
        }
    }
    throw std::runtime_error(std::string("overload missing: ") + name);
}

Il2CppObject* Invoke(const MethodInfo* method, void* object, std::initializer_list<void*> params = {}) {
    const auto& api = Il2Cpp::GetApi();
    if (!api.runtime_invoke) {
        throw std::runtime_error("il2cpp_runtime_invoke unavailable");
    }
    Il2CppException* exception = nullptr;
    Il2CppObject* result = api.runtime_invoke(
        method,
        object,
        params.size() ? const_cast<void**>(params.begin()) : nullptr,
        &exception
    );
    if (exception) {
        auto* exObj = reinterpret_cast<Il2CppObject*>(exception);
        Il2CppClass* exClass = api.object_get_class ? api.object_get_class(exObj) : exObj->klass;
        const char* exNs = (exClass && api.class_get_namespace) ? api.class_get_namespace(exClass) : "";
        const char* exName = (exClass && api.class_get_name) ? api.class_get_name(exClass) : "Exception";
        throw std::runtime_error(std::string("managed exception: ") + (exNs ? exNs : "") + "." + (exName ? exName : "Exception"));
    }
    return result;
}

Il2CppObject* Call(void* object, const char* name, std::initializer_list<void*> params = {}) {
    if (!object) {
        throw std::runtime_error(std::string("null object: ") + name);
    }
    Il2CppClass* klass = ObjectClass(object);
    const auto key = std::make_tuple(klass, std::string(name), params.size());
    auto found = metaCache.methods.find(key);
    if (found == metaCache.methods.end()) {
        found = metaCache.methods.emplace(
            key,
            FindMethodInHierarchy(klass, name, static_cast<int>(params.size()))
        ).first;
    }
    return Invoke(found->second, object, params);
}

template <typename T>
T Unbox(Il2CppObject* object) {
    if (!object) {
        throw std::runtime_error("null boxed result");
    }
    const auto& api = Il2Cpp::GetApi();
    if (!api.object_unbox) {
        throw std::runtime_error("il2cpp_object_unbox unavailable");
    }
    return *static_cast<T*>(api.object_unbox(object));
}

template <typename T>
T Field(void* object, const char* fieldName) {
    if (!object) {
        return T{};
    }
    const auto& api = Il2Cpp::GetApi();
    for (Il2CppClass* klass = ObjectClass(object); klass; klass = api.class_get_parent ? api.class_get_parent(klass) : nullptr) {
        FieldInfo* field = api.class_get_field_from_name(klass, fieldName);
        if (!field) {
            continue;
        }
        T value{};
        if (api.field_get_value) {
            api.field_get_value(static_cast<Il2CppObject*>(object), field, &value);
            return value;
        }
        if (api.field_get_offset) {
            const size_t offset = api.field_get_offset(field);
            std::memcpy(&value, static_cast<const uint8_t*>(object) + offset, sizeof(T));
            return value;
        }
    }
    throw std::runtime_error(std::string("field missing: ") + fieldName);
}

Il2CppObject* TypeObject(Il2CppClass* klass) {
    const auto& api = Il2Cpp::GetApi();
    return api.type_get_object(api.class_get_type(klass));
}

Il2CppString* ManagedText(std::string_view value) {
    return Il2Cpp::NewStringUtf8(value);
}

std::string_view ClassName(void* object) {
    if (!object) {
        return {};
    }
    const auto& api = Il2Cpp::GetApi();
    const char* raw = api.class_get_name ? api.class_get_name(ObjectClass(object)) : nullptr;
    return raw ? std::string_view(raw) : std::string_view{};
}

bool Alive(void* object) {
    if (!object) {
        return false;
    }
    if (!metaCache.isAlive) {
        metaCache.isAlive = FindMethodInHierarchy(Core("Object"), "IsNativeObjectAlive", 1);
    }
    using IsAliveFn = bool (*)(void*, const MethodInfo*);
    void* ptr = Il2Cpp::MethodPointer(metaCache.isAlive);
    if (!ptr) {
        return false;
    }
    return reinterpret_cast<IsAliveFn>(ptr)(object, metaCache.isAlive);
}

void Destroy(void* object) {
    if (Alive(object)) {
        Invoke(FindMethodInHierarchy(Core("Object"), "Destroy", 1), nullptr, {object});
    }
}

int PageSlot(std::string_view name) noexcept {
    if (name == "HomeStoryPageView" || name == "HomeStoryActor") return 0;
    if (name == "HomeIdolPageView" || name == "HomeIdolActor") return 1;
    if (name == "HomePageView" || name == "HomeTopActor") return kHomeSlot;
    if (name == "HomePvpPageView" || name == "HomeContestActor") return 3;
    return -1;
}

int PageOf(void* object) {
    return object ? PageSlot(ClassName(object)) : -1;
}

float RebaseY(Rect parent, Rect content, float y) noexcept {
    return content.y + (y - parent.y) * content.height / parent.height;
}

float ButtonTop(Rect parent, Rect button, V2 anchorMin, V2 anchorMax, V2 pivot, V2 position) noexcept {
    const float anchorY = anchorMin.y + (anchorMax.y - anchorMin.y) * pivot.y;
    return parent.y + parent.height * anchorY + position.y + button.y + button.height;
}

float TextBubbleWidth(float textWidth, float horizontalPadding, float minimum, float maximum) noexcept {
    return std::clamp(std::ceil(textWidth + horizontalPadding), minimum, maximum);
}

Rect DialogueBox(
    float left,
    float levelBottom,
    float switcherTop,
    float width,
    float textHeight,
    float fontSize,
    float verticalPadding
) noexcept {
    const float height = std::ceil((std::max)(fontSize, textHeight) + verticalPadding);
    return {left, (levelBottom + switcherTop - height) * 0.5f, width, height};
}

struct Bubble {
    GcRef glassImage;
    GcRef glassBlur;
    int glassChecks = 0;
    void CheckGlass();
    float minBubbleWidth = 424.0f;
    float bubbleWidth = 520.0f;
    float currentBubbleWidth = 424.0f;
    float fontSize = 32.0f;
    float textHeight = 0.0f;
    V2 textPadding{40.0f, 40.0f};
    GcRef nativeTemplate;
    GcRef root;
    GcRef label;
    GcRef bubble;
    GcRef opacity;
    float lastOpacity = -1.0f;
    Rect positionedBox{};
    V2 positionedOrigin{};
    bool hasPosition = false;
    std::string caption;
    std::string activeCue;
    float measuredWidth = 0.0f;

    void SetCaption(const std::string& text) {
        caption = text;
        measuredWidth = 0.0f;
    }

    void SetVisible(bool visible) {
        if (Alive(root.Get())) {
            Call(root.Get(), "SetActive", {&visible});
        }
    }

    void Release() {
        SetVisible(false);
        Destroy(root.Get());
        root.Set();
        label.Set();
        bubble.Set();
        opacity.Set();
        glassImage.Set();
        glassBlur.Set();
        glassChecks = 0;
        lastOpacity = -1.0f;
        hasPosition = false;
        caption.clear();
        measuredWidth = 0.0f;
    }

    void SetMessage(const std::string& subtitle) {
        SetVisible(true);
        bool isUser = false;
        Call(bubble.Get(), "SetMessage", {ManagedText(subtitle), &isUser});
        Call(Field<void*>(bubble.Get(), "_messageText"), "CompleteAnimation");
    }
};

struct HomeScene final : vs::Scene, Bubble {
    bool buildDeferred = false;
    bool shown = false;
    int page = kHomeSlot;
    float leftOffset = 40.0f;
    std::array<GcRef, 4> views;
    std::array<GcRef, 4> actors;
    GcRef levelTransform;
    GcRef switcherTransform;
    GcRef headerCanvas;
    GcRef contentCanvas;
    GcRef headerFade;
    Clock::time_point nextLayoutLookup{};
    const MethodInfo* getActor = nullptr;
    const MethodInfo* getCurrentPage = nullptr;

    [[nodiscard]] bool Enabled() const override { return IsPageEnabled(Page::Home); }
    [[nodiscard]] bool Accepts(std::string_view, void* actor) const override {
        return !actor || actors[static_cast<size_t>(page)].Get() == actor;
    }
    bool Prepare() override;
    float FollowFade() override;
    bool Display(const std::string& subtitle) override;
    void Reposition() override;
    void Hide() override { SetVisible(false); }

    void ReleaseLayout() {
        Release();
        levelTransform.Set();
        switcherTransform.Set();
        headerFade.Set();
        headerCanvas.Set();
        contentCanvas.Set();
        nextLayoutLookup = {};
    }

    void ReleaseAll() {
        ReleaseLayout();
        for (auto& view : views) {
            view.Set();
        }
        for (auto& actor : actors) {
            actor.Set();
        }
        nativeTemplate.Set();
        shown = false;
        buildDeferred = false;
        page = kHomeSlot;
        rebuild = false;
        uiHidden = false;
        uiFailed = false;
        getActor = nullptr;
        getCurrentPage = nullptr;
    }
};

HomeScene& Data() {
    static HomeScene* scene = new HomeScene;
    return *scene;
}

vs::Playback<GcRef>& Playback() {
    static vs::Playback<GcRef>* playback = new vs::Playback<GcRef>;
    return *playback;
}

struct PendingCatalog {
    vs::Catalog catalog;
    float fontSize = 32.0f;
    V2 textPadding{28.0f, 16.0f};
    float leftOffset = 40.0f;
    float bubbleWidth = 520.0f;
    float minBubbleWidth = 424.0f;
    bool hasLayout = false;
};

std::mutex stateMutex;
std::mutex catalogMutex;
std::shared_ptr<const PendingCatalog> pendingCatalog;
std::atomic<uint64_t> pendingCatalogGen{0};
uint64_t appliedCatalogGen = 0; // Accessed on Unity main thread (or in Shutdown) only.
bool catalogLoaded = false;
bool hooksInstalled = false;
const MethodInfo* isEndOrStop = nullptr;
std::atomic<bool> listening{false};
std::atomic<uint32_t> catalogLineCount{0};
Clock::time_point nextTickTime{};

void ApplyPendingCatalogOnMainThread() {
    const uint64_t latest = pendingCatalogGen.load(std::memory_order_acquire);
    if (latest == appliedCatalogGen) {
        return;
    }
    std::shared_ptr<const PendingCatalog> snap;
    {
        std::scoped_lock lock(catalogMutex);
        snap = pendingCatalog;
    }
    appliedCatalogGen = latest;

    auto& playback = Playback();
    auto& scene = Data();
    if (!snap) {
        playback.catalog = vs::Catalog{};
        return;
    }
    playback.catalog = snap->catalog;
    if (snap->hasLayout) {
        const bool layoutChanged =
            scene.fontSize != snap->fontSize ||
            scene.textPadding.x != snap->textPadding.x ||
            scene.textPadding.y != snap->textPadding.y ||
            scene.leftOffset != snap->leftOffset ||
            scene.bubbleWidth != snap->bubbleWidth ||
            scene.minBubbleWidth != snap->minBubbleWidth;
        scene.fontSize = snap->fontSize;
        scene.textPadding = snap->textPadding;
        scene.leftOffset = snap->leftOffset;
        scene.bubbleWidth = snap->bubbleWidth;
        scene.minBubbleWidth = snap->minBubbleWidth;
        if (layoutChanged) {
            scene.rebuild = true;
        }
    }
}

enum class EventKind {
    ViewReady,
    ActorReady,
    PageShown,
    PageHidden,
    ScreenDestroyed,
    UiHidden,
    UiRestored,
    Played,
    Stopped,
    DialogueStarted,
    DialogueStopped,
    ScheduleTapped,
};

struct Event {
    EventKind kind;
    GcRef object;
    GcRef actor;
    Clock::time_point time = Clock::now();
    std::string cue;
    int page;

    explicit Event(
        EventKind value,
        void* instance = nullptr,
        void* boundActor = nullptr,
        std::string id = {},
        int slot = -1
    )
        : kind(value), cue(std::move(id)), page(slot) {
        object.Set(instance);
        actor.Set(boundActor);
    }
};

struct Mailbox {
    std::mutex mutex;
    std::deque<Event> events;
    std::atomic<bool> queued{false};
    std::atomic<unsigned long> mainThread{0};
};

Mailbox& Inbox() {
    static Mailbox* mailbox = new Mailbox;
    return *mailbox;
}

void Post(Event event) {
    if (!listening.load(std::memory_order_acquire)) {
        return;
    }
    Mailbox& mailbox = Inbox();
    std::scoped_lock lock(mailbox.mutex);
    mailbox.events.emplace_back(std::move(event));
    mailbox.queued.store(true, std::memory_order_release);
}

std::deque<Event> TakeEvents() {
    std::deque<Event> events;
    Mailbox& mailbox = Inbox();
    {
        std::scoped_lock lock(mailbox.mutex);
        events.swap(mailbox.events);
        mailbox.queued.store(false, std::memory_order_release);
    }
    return events;
}

thread_local bool inTick = false;

float HomeScene::FollowFade() {
    if (!Alive(root.Get()) || !Alive(opacity.Get()) || !Alive(headerFade.Get())) {
        return -1.0f;
    }
    float alpha = Unbox<float>(Call(headerFade.Get(), "get_alpha"));
    alpha = std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 0.0f;
    if (alpha != lastOpacity) {
        Call(opacity.Get(), "set_alpha", {&alpha});
        lastOpacity = alpha;
    }
    return alpha;
}

void* NewObject(const char* name, void* parent) {
    const auto& api = Il2Cpp::GetApi();
    Il2CppClass* objectClass = Core("GameObject");
    Il2CppArray* array = api.array_new(FindClassRequired("mscorlib.dll", "System", "Type"), uintptr_t(1));
    GcRef arrayRef;
    arrayRef.Set(array);
    void** slot = array->vector;
    if (api.gc_wbarrier_set_field) {
        api.gc_wbarrier_set_field(reinterpret_cast<Il2CppObject*>(array), slot, TypeObject(Core("RectTransform")));
    } else {
        *slot = TypeObject(Core("RectTransform"));
    }
    Il2CppObject* object = api.object_new(objectClass);
    GcRef objectRef;
    objectRef.Set(object);
    Invoke(FindMethodInHierarchy(objectClass, ".ctor", 2), object, {ManagedText(name), array});
    bool active = false;
    bool worldPositionStays = false;
    Call(object, "SetActive", {&active});
    Il2CppObject* transform = Call(object, "get_transform");
    Call(transform, "SetParent", {parent, &worldPositionStays});
    V3 scale{1.0f, 1.0f, 1.0f};
    Call(transform, "set_localScale", {&scale});
    Il2CppObject* parentObject = Call(parent, "get_gameObject");
    int layer = Unbox<int>(Call(parentObject, "get_layer"));
    Call(object, "set_layer", {&layer});
    return object;
}

void* Add(void* object, Il2CppClass* klass) {
    if (!metaCache.addComponent) {
        metaCache.addComponent = TypeArgumentMethod(Core("GameObject"), "AddComponent");
    }
    return Invoke(metaCache.addComponent, object, {TypeObject(klass)});
}

void Stretch(void* object, V2 inset = {0.0f, 0.0f}) {
    Il2CppObject* transform = Call(object, "get_transform");
    V2 zero{0.0f, 0.0f};
    V2 one{1.0f, 1.0f};
    V2 center{0.5f, 0.5f};
    V2 delta{-inset.x, -inset.y};
    V3 scale{1.0f, 1.0f, 1.0f};
    Call(transform, "set_anchorMin", {&zero});
    Call(transform, "set_anchorMax", {&one});
    Call(transform, "set_pivot", {&center});
    Call(transform, "set_sizeDelta", {&delta});
    Call(transform, "set_anchoredPosition", {&zero});
    Call(transform, "set_localScale", {&scale});
}

void* ChildObject(void* transform, const char* path) {
    Il2CppObject* child = Call(transform, "Find", {ManagedText(path)});
    return Alive(child) ? Call(child, "get_gameObject") : nullptr;
}

void* ChildComponent(void* object, Il2CppClass* klass) {
    bool includeInactive = true;
    return Invoke(
        Overload(Core("GameObject"), "GetComponentInChildren", {"System.Type", "System.Boolean"}),
        object,
        {TypeObject(klass), &includeInactive}
    );
}

void* MakeBubbleSprite(void* texture, void* original) {
    struct Bounds { float x, y, width, height; };
    struct Insets { float left, bottom, right, top; };
    auto source = Unbox<Bounds>(Call(original, "get_rect"));
    float w = float(Unbox<int>(Call(texture, "get_width")));
    float h = float(Unbox<int>(Call(texture, "get_height")));
    if (w <= 0 || h <= 0 || source.width <= 0 || source.height <= 0) return nullptr;
    Bounds rect{0, 0, w, h};
    V2 pivot{0.5f, 0.5f};
    auto border = Unbox<Insets>(Call(original, "get_border"));
    float sx = w / source.width, sy = h / source.height;
    border.left *= sx; border.right *= sx;
    border.bottom *= sy; border.top *= sy;
    float ppu = Unbox<float>(Call(original, "get_pixelsPerUnit")) * (std::min)(sx, sy);
    unsigned extrude = 0;
    int mesh = 0;
    static const MethodInfo* create = Overload(Core("Sprite"), "Create", {
        "UnityEngine.Texture2D", "UnityEngine.Rect", "UnityEngine.Vector2", "System.Single",
        "System.UInt32", "UnityEngine.SpriteMeshType", "UnityEngine.Vector4"});
    return Invoke(create, nullptr, {texture, &rect, &pivot, &ppu, &extrude, &mesh, &border});
}

template <size_t N>
void LoadBubbleTexture(GcRef& texture, const unsigned char (&png)[N]) {
    const auto& api = Il2Cpp::GetApi();
    if (!api.array_new || !api.object_new) {
        throw std::runtime_error("Bubble PNG allocation failed");
    }
    Il2CppArray* bytes = api.array_new(FindClassRequired("mscorlib.dll", "System", "Byte"), uintptr_t(N));
    if (!bytes) throw std::runtime_error("Bubble PNG allocation failed");
    GcRef keepBytes;
    keepBytes.Set(bytes);
    const auto span = Il2Cpp::GetArraySpan<unsigned char>(bytes);
    if (span.size() < N) throw std::runtime_error("Bubble PNG allocation failed");
    std::copy_n(png, N, span.data());
    Il2CppClass* klass = Core("Texture2D");
    texture.Set(api.object_new(klass));
    int width = 2, height = 2;
    Invoke(FindMethodInHierarchy(klass, ".ctor", 2), texture.Get(), {&width, &height});
    Il2CppClass* conversion = FindClassRequired("UnityEngine.ImageConversionModule.dll", "UnityEngine", "ImageConversion");
    const MethodInfo* load = Overload(conversion, "LoadImage", {
        "UnityEngine.Texture2D", "System.Byte[]", "System.Boolean"});
    bool markNonReadable = false;
    if (!Unbox<bool>(Invoke(load, nullptr, {texture.Get(), bytes, &markNonReadable})))
        throw std::runtime_error("Embedded bubble PNG decode failed");
}

bool SelectBubbleSprites(void*& background, void*& frame) {
    try {
        struct Pair { GcRef bg, edge; };
        static auto cache = new Pair;
        if (!Alive(cache->bg.Get()) || !Alive(cache->edge.Get())) {
            GcRef a, b;
            LoadBubbleTexture(a, HomeVoiceBubblePng::Background);
            LoadBubbleTexture(b, HomeVoiceBubblePng::Frame);
            Pair next;
            next.bg.Set(MakeBubbleSprite(a.Get(), background));
            next.edge.Set(MakeBubbleSprite(b.Get(), frame));
            if (!Alive(next.bg.Get()) || !Alive(next.edge.Get()))
                throw std::runtime_error("Sprite creation failed");
            *cache = std::move(next);
        }
        background = cache->bg.Get();
        frame = cache->edge.Get();
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

std::string GlassName(void* object) {
    if (!Alive(object)) return "<none>";
    auto* name = reinterpret_cast<Il2CppString*>(Call(object, "get_name"));
    return name ? Il2Cpp::ManagedStringToUtf8(name) : "<unnamed>";
}

void GlassFallback(void* image, void* blur) {
    bool off = false;
    if (Alive(blur)) Call(blur, "set_enabled", {&off});
    // The original Image is now only a mask. Hide it without hiding its PNG children.
    Color clear{1, 1, 1, 0};
    Call(image, "set_color", {&clear});
}

void Bubble::CheckGlass() {
    // The root starts at alpha zero. Wait for visible canvas updates before
    // checking the native component's registration and rendered material.
    if (!glassChecks || lastOpacity == 0.0f) return;
    auto image = glassImage.Get(), blur = glassBlur.Get();
    try {
        if (!Alive(image)) { glassChecks = 0; return; }
        if (!Alive(blur)) { glassChecks = 0; GlassFallback(image, nullptr); return; }
        if (!Unbox<bool>(Call(image, "get_isActiveAndEnabled"))) return;
        if (--glassChecks) return;
        bool enabled = Unbox<bool>(Call(blur, "get_isActiveAndEnabled"));
        bool registered = true;
        try { registered = Field<bool>(blur, "_isBlurEnabled"); }
        catch (const std::exception&) { /* Check the rendered shader below. */ }
        auto material = Call(image, "get_materialForRendering");
        auto shader = Alive(material) ? Call(material, "get_shader") : nullptr;
        auto shaderName = GlassName(shader);
        if (!enabled || !registered || !Alive(shader) || shaderName == "UI/Default") {
            GlassFallback(image, blur);
            return;
        }
    } catch (const std::exception&) {
        glassChecks = 0;
        try { if (Alive(image)) GlassFallback(image, blur); } catch (...) {}
    }
}

void RoundedBackground(Bubble& state, void* animationTransform) {
    Il2CppObject* atlas = Invoke(
        Overload(Core("Resources"), "Load", {"System.String", "System.Type"}),
        nullptr,
        {ManagedText("commonatlas"), TypeObject(FindClassRequired("UnityEngine.CoreModule.dll", "UnityEngine.U2D", "SpriteAtlas"))}
    );
    if (!Alive(atlas)) {
        throw std::runtime_error("native CommonAtlas resource missing");
    }
    GcRef atlasRef;
    atlasRef.Set(atlas);
    void* background = Call(atlas, "GetSprite", {ManagedText("bg_round_r32_64px")});
    if (!Alive(background)) {
        throw std::runtime_error("native rounded dialogue background missing");
    }
    GcRef backgroundRef;
    backgroundRef.Set(background);
    void* frame = Call(atlas, "GetSprite", {ManagedText("frame_round_r32_b4_64px")});
    if (!Alive(frame)) {
        throw std::runtime_error("native rounded dialogue frame missing");
    }
    GcRef frameRef;
    frameRef.Set(frame);
    void* backgroundObject = ChildObject(animationTransform, "Message Background/Vertical/Message Image");
    if (!Alive(backgroundObject)) {
        throw std::runtime_error("native dialogue background object missing");
    }
    void* frameObject = ChildObject(Call(backgroundObject, "get_transform"), "frame");
    if (!Alive(frameObject)) {
        throw std::runtime_error("native dialogue frame object missing");
    }
    void* backgroundImage = ChildComponent(backgroundObject, Ui("Image"));
    void* frameImage = ChildComponent(frameObject, Ui("Image"));
    if (!Alive(backgroundImage) || !Alive(frameImage)) {
        throw std::runtime_error("native dialogue background/frame Image missing");
    }
    bool disabled = false;
    for (const char* effectName : {"LinearGradientGlass", "LinearGradient"}) {
        void* effect = ChildComponent(
            backgroundObject,
            FindClassRequired("campus-submodule.Runtime.dll", "Campus.Common", effectName)
        );
        if (Alive(effect)) {
            Call(effect, "set_enabled", {&disabled});
        }
    }
    Il2CppObject* material = Invoke(FindMethodInHierarchy(Ui("Graphic"), "get_defaultGraphicMaterial", 0), nullptr);
    if (!Alive(material)) {
        throw std::runtime_error("default native UI material missing");
    }
    Color white{1.0f, 1.0f, 1.0f, 1.0f};
    Call(frameImage, "set_material", {material});
    Call(frameImage, "set_color", {&white});
    Call(backgroundImage, "set_color", {&white});
    bool custom = SelectBubbleSprites(background, frame);
    void* blur = nullptr;
    void* overlay = nullptr;
    try {
        auto klass = FindClassRequired("campus-submodule.Runtime.dll", "Campus.Common", "BackgroundBlur");
        blur = Invoke(TypeArgumentMethod(Core("GameObject"), "GetComponent"), backgroundObject, {TypeObject(klass)});
        if (custom && Alive(blur)) {
            bool on = true;
            Call(blur, "set_enabled", {&disabled});
            // Leave the native rounded mask on the ADV Image. Draw the PNG
            // in a separate first child, before the existing frame.
            overlay = NewObject("HomeVoiceGlassPNG", Call(backgroundObject, "get_transform"));
            Stretch(overlay);
            Call(Call(overlay, "get_transform"), "SetAsFirstSibling");
            auto png = Add(overlay, Ui("Image"));
            Call(png, "set_raycastTarget", {&disabled});
            Call(png, "set_material", {material});
            Call(png, "set_color", {&white});
            Call(png, "set_sprite", {background});
            int slice = 1, neutral = 0;
            Call(png, "set_type", {&slice});
            float zero = 0.0f;
            Call(blur, "set_Brightness", {&neutral});
            Call(blur, "set_SourceOpacity", {&zero});
            Call(blur, "set_MixWhiteAmout", {&zero});
            // UIBase BACKGROUND_BLUR weights _BlurTex by smoothstep(0, softness, alpha).
            // Configure only this clone before OnEnable builds its rendering material.
            const auto& api = Il2Cpp::GetApi();
            FieldInfo* softnessField = api.class_get_field_from_name
                ? api.class_get_field_from_name(ObjectClass(blur), "_alphaSoftness") : nullptr;
            if (!softnessField) throw std::runtime_error("BackgroundBlur softness unavailable");
            float softness = 1.0f;
            if (api.field_set_value) {
                api.field_set_value(static_cast<Il2CppObject*>(blur), softnessField, &softness);
            } else if (api.field_get_offset) {
                const size_t offset = api.field_get_offset(softnessField);
                if (!offset) throw std::runtime_error("BackgroundBlur softness unavailable");
                std::memcpy(static_cast<uint8_t*>(blur) + offset, &softness, sizeof(softness));
            } else {
                throw std::runtime_error("BackgroundBlur softness write unavailable");
            }
            if (Field<float>(blur, "_alphaSoftness") != softness)
                throw std::runtime_error("BackgroundBlur softness write failed");
            // Inverse smoothstep(0.35) for the opaque center of the rounded mask.
            Color mask{1.0f, 1.0f, 1.0f, 0.3986103f};
            Call(backgroundImage, "set_color", {&mask});
            Call(blur, "set_enabled", {&on});
            Call(overlay, "SetActive", {&on});
            state.glassImage.Set(backgroundImage);
            state.glassBlur.Set(blur);
            background = backgroundRef.Get();
            state.glassChecks = 4;
        } else {
            if (Alive(blur)) Call(blur, "set_enabled", {&disabled});
            Call(backgroundImage, "set_material", {material});
        }
    } catch (const std::exception&) {
        if (overlay) Destroy(overlay);
        if (Alive(blur)) Call(blur, "set_enabled", {&disabled});
        Call(backgroundImage, "set_color", {&white});
        Call(backgroundImage, "set_material", {material});
    }
    int sliced = 1; // UnityEngine.UI.Image.Type.Sliced
    Call(backgroundImage, "set_overrideSprite", {nullptr});
    Call(backgroundImage, "set_sprite", {background});
    Call(backgroundImage, "set_type", {&sliced});
    Call(frameImage, "set_overrideSprite", {nullptr});
    Call(frameImage, "set_sprite", {frame});
    Call(frameImage, "set_type", {&sliced});
}

void* ContentParent(void* home) {
    for (Il2CppObject* transform = Call(home, "get_transform"); transform; transform = Call(transform, "get_parent")) {
        auto* name = reinterpret_cast<const Il2CppString*>(Call(transform, "get_name"));
        if (name && Il2Cpp::ManagedStringToUtf8(name) == "UIContentArea") {
            return transform;
        }
    }
    throw std::runtime_error("HomeTopScreen UIContentArea not found");
}

void* RootCanvas(void* transform) {
    if (!metaCache.canvasClass) {
        metaCache.canvasClass = FindClassRequired("UnityEngine.UIModule.dll", "UnityEngine", "Canvas");
    }
    if (!metaCache.getComponent) {
        metaCache.getComponent = TypeArgumentMethod(Core("GameObject"), "GetComponent");
    }
    for (void* current = transform; Alive(current); current = Call(current, "get_parent")) {
        Il2CppObject* canvas = Invoke(
            metaCache.getComponent,
            Call(current, "get_gameObject"),
            {TypeObject(metaCache.canvasClass)}
        );
        if (Alive(canvas)) {
            return Call(canvas, "get_rootCanvas");
        }
    }
    return nullptr;
}

void* FindLevelTransform() {
    if (!metaCache.findObjectsOfType) {
        metaCache.findObjectsOfType = Overload(
            Core("Object"),
            "FindObjectsOfType",
            {"System.Type", "System.Boolean"}
        );
    }
    if (!metaCache.levelClass) {
        metaCache.levelClass = FindClassRequired("Assembly-CSharp.dll", "Campus.Common", "ProduceLevelButtonView");
    }
    bool includeInactive = false;
    auto* array = reinterpret_cast<Il2CppArray*>(
        Invoke(metaCache.findObjectsOfType, nullptr, {TypeObject(metaCache.levelClass), &includeInactive})
    );
    if (!array) {
        return nullptr;
    }
    GcRef arrayRef;
    arrayRef.Set(array);
    const auto entries = Il2Cpp::GetArraySpan<void*>(array);
    for (void* entry : entries) {
        if (!Alive(entry)) {
            continue;
        }
        Il2CppObject* transform = Call(entry, "get_transform");
        for (void* current = transform; Alive(current); current = Call(current, "get_parent")) {
            auto* name = reinterpret_cast<const Il2CppString*>(Call(current, "get_name"));
            if (name && Il2Cpp::ManagedStringToUtf8(name).find("OutGameHeader") != std::string::npos) {
                return transform;
            }
        }
    }
    return nullptr;
}

bool BindLayout(HomeScene& scene, void* parent, void* home) {
    if (Alive(scene.levelTransform.Get()) && Alive(scene.switcherTransform.Get()) &&
        Alive(scene.headerCanvas.Get()) && Alive(scene.contentCanvas.Get()) && Alive(scene.headerFade.Get())) {
        return true;
    }
    const Clock::time_point now = Clock::now();
    if (now < scene.nextLayoutLookup) {
        return false;
    }
    scene.nextLayoutLookup = now + std::chrono::milliseconds(250);
    void* switcher = ChildObject(Call(home, "get_transform"), "PageRoot/ContentRoot/LeftRoot/CharacterSwitcherRoot");
    void* level = FindLevelTransform();
    if (!Alive(level) || !Alive(switcher)) {
        InfoOnce(
            Diag().infoBindLayoutMissing,
            !Alive(level)
                ? "BindLayout waiting: ProduceLevelButtonView under OutGameHeader not found"
                : "BindLayout waiting: CharacterSwitcherRoot not found"
        );
        return false;
    }
    void* headerCanvas = RootCanvas(level);
    void* contentCanvas = RootCanvas(parent);
    if (!Alive(headerCanvas) || !Alive(contentCanvas)) {
        InfoOnce(
            Diag().infoBindLayoutMissing,
            !Alive(headerCanvas)
                ? "BindLayout waiting: header rootCanvas not found"
                : "BindLayout waiting: content rootCanvas not found"
        );
        return false;
    }
    if (!metaCache.headerClass) {
        metaCache.headerClass = FindClassRequired("Assembly-CSharp.dll", "Campus.OutGame", "OutGameHeaderView");
    }
    if (!metaCache.getComponent) {
        metaCache.getComponent = TypeArgumentMethod(Core("GameObject"), "GetComponent");
    }
    void* headerFade = nullptr;
    for (void* current = level; Alive(current); current = Call(current, "get_parent")) {
        Il2CppObject* header = Invoke(
            metaCache.getComponent,
            Call(current, "get_gameObject"),
            {TypeObject(metaCache.headerClass)}
        );
        if (Alive(header)) {
            headerFade = Field<void*>(header, "_contentFade");
            break;
        }
    }
    if (!Alive(headerFade)) {
        return false;
    }
    scene.levelTransform.Set(level);
    scene.switcherTransform.Set(Call(switcher, "get_transform"));
    scene.headerCanvas.Set(headerCanvas);
    scene.contentCanvas.Set(contentCanvas);
    scene.headerFade.Set(headerFade);
    return true;
}

bool CanvasCamera(void* canvas, void*& camera) {
    camera = nullptr;
    if (Unbox<int>(Call(canvas, "get_renderMode")) == 0) {
        return true;
    }
    camera = Call(canvas, "get_worldCamera");
    return Alive(camera);
}

bool ScreenToContent(void* contentCanvas, void* parent, V2 screen, V2& local) {
    void* targetCamera = nullptr;
    if (!CanvasCamera(contentCanvas, targetCamera)) {
        return false;
    }
    if (!metaCache.rectUtilityClass) {
        metaCache.rectUtilityClass = FindClassRequired("UnityEngine.UIModule.dll", "UnityEngine", "RectTransformUtility");
    }
    if (!metaCache.toLocalPoint) {
        metaCache.toLocalPoint = FindMethodInHierarchy(
            metaCache.rectUtilityClass,
            "ScreenPointToLocalPointInRectangle",
            4
        );
    }
    return Unbox<bool>(Invoke(metaCache.toLocalPoint, nullptr, {parent, &screen, targetCamera, &local}));
}

bool CanvasPoint(void* sourceCanvas, void* contentCanvas, void* source, V3 point, void* parent, V2& local) {
    void* sourceCamera = nullptr;
    if (!CanvasCamera(sourceCanvas, sourceCamera)) {
        return false;
    }
    const V3 world = Unbox<V3>(Call(source, "TransformPoint", {&point}));
    if (!metaCache.rectUtilityClass) {
        metaCache.rectUtilityClass = FindClassRequired("UnityEngine.UIModule.dll", "UnityEngine", "RectTransformUtility");
    }
    if (!metaCache.toScreenPoint) {
        metaCache.toScreenPoint = FindMethodInHierarchy(
            metaCache.rectUtilityClass,
            "WorldToScreenPoint",
            2
        );
    }
    V3 worldCopy = world;
    const V2 screen = Unbox<V2>(Invoke(metaCache.toScreenPoint, nullptr, {sourceCamera, &worldCopy}));
    return ScreenToContent(contentCanvas, parent, screen, local);
}

bool PlaceBubble(Bubble& bubbleState, void* transform, Rect content, Rect box) {
    if (!content.Valid() || !box.Valid() || box.width > content.width || box.height > content.height) {
        return false;
    }
    box.x = std::clamp(box.x, content.x, content.Right() - box.width);
    box.y = std::clamp(box.y, content.y, content.Top() - box.height);
    if (bubbleState.hasPosition &&
        content.x == bubbleState.positionedOrigin.x &&
        content.y == bubbleState.positionedOrigin.y &&
        std::abs(box.x - bubbleState.positionedBox.x) < 0.01f &&
        std::abs(box.y - bubbleState.positionedBox.y) < 0.01f &&
        box.width == bubbleState.positionedBox.width &&
        box.height == bubbleState.positionedBox.height) {
        return true;
    }
    V2 anchor{0.0f, 0.0f};
    V2 pivot{0.0f, 0.5f};
    V2 size{box.width, box.height};
    V2 position{box.x - content.x, box.y + box.height * 0.5f - content.y};
    Call(transform, "set_anchorMin", {&anchor});
    Call(transform, "set_anchorMax", {&anchor});
    Call(transform, "set_pivot", {&pivot});
    Call(transform, "set_sizeDelta", {&size});
    Call(transform, "set_anchoredPosition", {&position});
    bubbleState.positionedBox = box;
    bubbleState.positionedOrigin = {content.x, content.y};
    bubbleState.hasPosition = true;
    return true;
}

bool MeasureSubtitle(Bubble& bubbleState, float available) {
    if (!std::isfinite(available) || available <= bubbleState.textPadding.x) {
        return false;
    }
    const float limit = (std::min)(available, bubbleState.bubbleWidth);
    if (bubbleState.measuredWidth == limit) {
        return true;
    }
    const std::string& subtitle = bubbleState.caption;
    float unlimited = std::numeric_limits<float>::infinity();
    const V2 natural = Unbox<V2>(Call(bubbleState.label.Get(), "GetPreferredValues", {ManagedText(subtitle), &unlimited, &unlimited}));
    if (!std::isfinite(natural.x) || natural.x < 0.0f) {
        throw std::runtime_error("invalid preferred subtitle width");
    }
    bubbleState.currentBubbleWidth = TextBubbleWidth(
        natural.x,
        bubbleState.textPadding.x,
        (std::min)(bubbleState.minBubbleWidth, limit),
        limit
    );
    float width = bubbleState.currentBubbleWidth - bubbleState.textPadding.x;
    if (width <= 0.0f) {
        throw std::runtime_error("subtitle padding exceeds its available width");
    }
    float height = std::numeric_limits<float>::infinity();
    const V2 preferred = Unbox<V2>(Call(bubbleState.label.Get(), "GetPreferredValues", {ManagedText(subtitle), &width, &height}));
    if (!std::isfinite(preferred.y) || preferred.y < 0.0f) {
        throw std::runtime_error("invalid preferred subtitle height");
    }
    bubbleState.textHeight = preferred.y;
    bubbleState.measuredWidth = limit;
    return true;
}

bool HeaderPoint(HomeScene& scene, void* source, V3 point, void* parent, V2& local) {
    return CanvasPoint(scene.headerCanvas.Get(), scene.contentCanvas.Get(), source, point, parent, local);
}

void LogHomePosFail(const char* reason) noexcept {
    try {
        if (ShouldLogKey(Diag().homePosFailCount, kMaxMinorDiagLogs, std::string("homepos:") + reason)) {
            engine_log::InfoFmt("[HomeVoice] Home position skipped reason={}", reason);
        }
    } catch (...) {
    }
}

bool PositionBubble(HomeScene& scene) {
    Il2CppObject* transform = Call(scene.root.Get(), "get_transform");
    Il2CppObject* parent = Call(transform, "get_parent");
    void* home = scene.views[kHomeSlot].Get();
    if (!Alive(home) || !BindLayout(scene, parent, home)) {
        LogHomePosFail(!Alive(home) ? "home_view_dead" : "bind_layout_pending");
        return false;
    }
    const Rect content = Unbox<Rect>(Call(parent, "get_rect"));
    void* level = scene.levelTransform.Get();
    void* switcher = scene.switcherTransform.Get();
    const Rect switcherParent = Unbox<Rect>(Call(Call(switcher, "get_parent"), "get_rect"));
    const Rect levelRect = Unbox<Rect>(Call(level, "get_rect"));
    Il2CppObject* headerRoot = Call(level, "get_parent");
    const Rect headerRect = Unbox<Rect>(Call(headerRoot, "get_rect"));
    const Rect switcherRect = Unbox<Rect>(Call(switcher, "get_rect"));
    if (content.width <= 0 || content.height <= 0 || switcherParent.height <= 0 ||
        headerRect.width <= 0 || levelRect.height <= 0 || switcherRect.height <= 0) {
        LogHomePosFail("invalid_rect");
        return false;
    }
    V2 levelBottom{};
    V2 headerLeft{};
    if (!HeaderPoint(scene, level, {levelRect.x, levelRect.y, 0.0f}, parent, levelBottom) ||
        !HeaderPoint(scene, headerRoot, {headerRect.x + scene.leftOffset, headerRect.y + headerRect.height, 0.0f}, parent, headerLeft)) {
        LogHomePosFail("header_point_failed");
        return false;
    }
    const V2 anchorMin = Unbox<V2>(Call(switcher, "get_anchorMin"));
    const V2 anchorMax = Unbox<V2>(Call(switcher, "get_anchorMax"));
    const V2 switcherPivot = Unbox<V2>(Call(switcher, "get_pivot"));
    const V2 switcherPosition = Unbox<V2>(Call(switcher, "get_anchoredPosition"));
    const float switcherTop = RebaseY(
        switcherParent,
        content,
        ButtonTop(switcherParent, switcherRect, anchorMin, anchorMax, switcherPivot, switcherPosition)
    );
    if (!MeasureSubtitle(scene, content.Right() - headerLeft.x)) {
        LogHomePosFail("measure_failed");
        return false;
    }
    const Rect box = DialogueBox(
        headerLeft.x,
        levelBottom.y,
        switcherTop,
        scene.currentBubbleWidth,
        scene.textHeight,
        scene.fontSize,
        scene.textPadding.y
    );
    if (!PlaceBubble(scene, transform, content, box)) {
        LogHomePosFail("place_failed");
        return false;
    }
    return true;
}

void DiscoverTemplate(Bubble& bubbleState) {
    if (Alive(bubbleState.nativeTemplate.Get())) {
        return;
    }
    Il2CppClass* resources = Core("Resources");
    Il2CppObject* prefab = Invoke(
        Overload(resources, "Load", {"System.String", "System.Type"}),
        nullptr,
        {ManagedText("verticaladv"), TypeObject(Core("GameObject"))}
    );
    if (!Alive(prefab)) {
        throw std::runtime_error("native verticaladv resource missing");
    }
    GcRef prefabRef;
    prefabRef.Set(prefab);
    void* presenter = ChildComponent(
        prefab,
        FindClassRequired("Assembly-CSharp.dll", "Campus.Common", "VerticalAdvPresenter")
    );
    if (!Alive(presenter)) {
        throw std::runtime_error("native VerticalAdvPresenter missing");
    }
    void* engine = Field<void*>(presenter, "_enginePrefab");
    if (!Alive(engine)) {
        throw std::runtime_error("native VerticalADVEngine prefab missing");
    }
    void* candidate = ChildComponent(
        Call(engine, "get_gameObject"),
        FindClassRequired("ADV.Runtime.dll", "Campus.ADV", "MessageContainer")
    );
    if (!Alive(candidate)) {
        throw std::runtime_error("native dialogue MessageContainer missing, including inactive children");
    }
    bubbleState.nativeTemplate.Set(candidate);
}

void BuildBubble(Bubble& bubbleState, void* parent, Page ownerPage = Page::Home) {
    DiscoverTemplate(bubbleState);
    Il2CppObject* source = Call(bubbleState.nativeTemplate.Get(), "get_gameObject");
    if (!Alive(source)) {
        throw std::runtime_error("native dialogue display tree missing");
    }
    void* root = NewObject("HomeVoiceSubtitleRoot", parent);
    bubbleState.root.Set(root);
    Il2CppObject* rootTransform = Call(root, "get_transform");
    Call(rootTransform, "SetAsLastSibling");
    bool yes = true;
    bool no = false;
    void* layoutElement = Add(root, Ui("LayoutElement"));
    Call(layoutElement, "set_ignoreLayout", {&yes});
    void* group = Add(root, FindClassRequired("UnityEngine.UIModule.dll", "UnityEngine", "CanvasGroup"));
    bubbleState.opacity.Set(group);
    Call(group, "set_blocksRaycasts", {&no});
    Call(group, "set_interactable", {&no});
    float alpha = 0.0f;
    Call(group, "set_alpha", {&alpha});
    Call(root, "SetActive", {&yes});

    const MethodInfo* instantiate = Overload(
        Core("Object"),
        "Instantiate",
        {"UnityEngine.Object", "UnityEngine.Transform", "System.Boolean"}
    );
    Il2CppObject* bubble = Invoke(instantiate, nullptr, {source, rootTransform, &no});
    Call(bubble, "set_name", {ManagedText("HomeVoiceNativeDialogueBubble")});
    void* dialogue = ChildComponent(bubble, ObjectClass(bubbleState.nativeTemplate.Get()));
    if (!Alive(dialogue)) {
        throw std::runtime_error("cloned dialogue MessageContainer missing");
    }
    bubbleState.bubble.Set(dialogue);
    Call(dialogue, "Show");
    Il2CppObject* bubbleTransform = Call(bubble, "get_transform");
    void* message = Field<void*>(dialogue, "_messageText");
    if (!Alive(message)) {
        throw std::runtime_error("cloned dialogue MessageText missing");
    }
    Il2CppObject* label = Call(message, "get_TargetTMP");
    if (!Alive(label)) {
        throw std::runtime_error("native dialogue body TMP missing");
    }
    bubbleState.label.Set(label);
    Call(label, "set_enableAutoSizing", {&no});
    Call(label, "set_fontSize", {&bubbleState.fontSize});
    Call(label, "set_enableWordWrapping", {&yes});
    int overflow = 0;
    Call(label, "set_overflowMode", {&overflow});
    Call(label, "set_richText", {&no});
    Call(label, "set_raycastTarget", {&no});
    int leftMiddle = 513; // TMPro.TextAlignmentOptions.Left
    Call(label, "set_alignment", {&leftMiddle});
    Stretch(bubble);

    void* animationRoot = ChildObject(bubbleTransform, "Animation Root");
    if (!Alive(animationRoot)) {
        throw std::runtime_error("native dialogue Animation Root missing");
    }
    Stretch(animationRoot);
    Il2CppObject* animationTransform = Call(animationRoot, "get_transform");
    for (const char* path : {
             "Message Background",
             "Message Background/Vertical",
             "Message Background/Vertical/Message Image",
         }) {
        void* child = ChildObject(animationTransform, path);
        if (!Alive(child)) {
            throw std::runtime_error(std::string("native dialogue display child missing: ") + path);
        }
        Stretch(child);
    }
    RoundedBackground(bubbleState, animationTransform);
    for (const char* path : {
             "Speaker Image",
             "Name Container",
             "Message Background/Vertical/Break Icon Container",
         }) {
        void* child = ChildObject(animationTransform, path);
        if (Alive(child)) {
            Call(child, "SetActive", {&no});
        }
    }
    Stretch(Call(label, "get_gameObject"), bubbleState.textPadding);

    auto* groups = reinterpret_cast<Il2CppArray*>(Invoke(
        Overload(Core("GameObject"), "GetComponentsInChildren", {"System.Type", "System.Boolean"}),
        bubble,
        {TypeObject(FindClassRequired("UnityEngine.UIModule.dll", "UnityEngine", "CanvasGroup")), &yes}
    ));
    if (!groups || groups->maxLength > 32) {
        throw std::runtime_error("invalid native canvas group array");
    }
    float visible = 1.0f;
    for (void* entry : Il2Cpp::GetArraySpan<void*>(groups)) {
        Call(entry, "set_alpha", {&visible});
        Call(entry, "set_interactable", {&no});
        Call(entry, "set_blocksRaycasts", {&no});
    }
    Call(bubble, "SetActive", {&yes});
    bubbleState.textHeight = 0.0f;
    bubbleState.currentBubbleWidth = bubbleState.minBubbleWidth;
    Call(root, "SetActive", {&no});
    alpha = 1.0f;
    Call(group, "set_alpha", {&alpha});
    InfoBuiltScene(ownerPage);
}

bool HomeScene::Prepare() {
    if (Clock::now() < nextLayoutLookup) {
        return false;
    }
    void* home = views[kHomeSlot].Get();
    if (!Alive(views[static_cast<size_t>(page)].Get()) ||
        !Alive(actors[static_cast<size_t>(page)].Get()) ||
        !Alive(home)) {
        return false;
    }
    if (buildDeferred) {
        buildDeferred = false;
        return false;
    }
    void* parent = ContentParent(home);
    if (!BindLayout(*this, parent, home)) {
        return false;
    }
    BuildBubble(*this, parent, Page::Home);
    return true;
}

bool HomeScene::Display(const std::string& subtitle) {
    SetCaption(subtitle);
    if (!PositionBubble(*this)) {
        return false;
    }
    SetMessage(subtitle);
    try {
        const std::string key = std::string("hdisp:") + activeCue;
        if (ShouldLogKey(Diag().homeDisplayedCount, kMaxMinorDiagLogs, key)) {
            engine_log::InfoFmt(
                "[HomeVoice] screen bubble displayed page=Home screen=HomeTopScreenPresenter cue={} box=({:.1f},{:.1f},{:.1f},{:.1f})",
                activeCue,
                positionedBox.x,
                positionedBox.y,
                positionedBox.width,
                positionedBox.height
            );
        }
    } catch (...) {
    }
    return true;
}

void HomeScene::Reposition() {
    PositionBubble(*this);
}

// --- VoiceScreens.inl mirror ---

struct Foreground {
    void* scene = nullptr;
    void* screen = nullptr;
    Page page = Page::Other;
    const char* lookupReason = nullptr;
};

std::string SafeClassName(void* object) {
    if (!object) {
        return "<null>";
    }
    try {
        if (!Alive(object)) {
            return "<dead>";
        }
        const std::string_view name = ClassName(object);
        return name.empty() ? "<unnamed>" : std::string(name);
    } catch (...) {
        return "<error>";
    }
}

std::string FormatRect(Rect r) {
    return std::format("({:.1f},{:.1f},{:.1f},{:.1f})", r.x, r.y, r.width, r.height);
}

Foreground CurrentScreen() {
    if (!metaCache.sceneInstance) {
        metaCache.sceneInstance = FindMethodInHierarchy(
            FindClassRequired("Assembly-CSharp.dll", "Campus.Common", "CampusScenePresenterBase"),
            "get_Instance",
            0
        );
    }
    Il2CppObject* scene = Invoke(metaCache.sceneInstance, nullptr);
    if (!scene) {
        return {nullptr, nullptr, Page::Other, "scene_null"};
    }
    if (!Alive(scene)) {
        return {scene, nullptr, Page::Other, "scene_dead"};
    }
    Il2CppObject* screen = Call(scene, "get_TopScreen");
    if (!screen) {
        return {scene, nullptr, Page::Other, "screen_null"};
    }
    if (!Alive(screen)) {
        return {scene, screen, Page::Other, "screen_dead"};
    }
    return {scene, screen, Layout::Identify(ClassName(screen)), nullptr};
}

bool InHierarchy(void* component) {
    return Alive(component) && Unbox<bool>(Call(Call(component, "get_gameObject"), "get_activeInHierarchy"));
}

struct Control {
    GcRef transform;
    GcRef canvas;

    void Bind(void* component, void* fallback = nullptr) {
        void* t = Alive(component) ? Call(component, "get_transform") : nullptr;
        if (Alive(fallback) && (!Alive(t) || !Unbox<Rect>(Call(t, "get_rect")).Valid())) {
            t = Call(fallback, "get_transform");
        }
        transform.Set(t);
        canvas.Set(Alive(t) ? RootCanvas(t) : nullptr);
    }

    Rect Bounds(void* parent, void* target, bool resting = false) const {
        void* t = transform.Get();
        if (!Alive(t) || !Alive(canvas.Get()) || (!resting && !InHierarchy(t))) {
            return {};
        }
        Rect rect = Unbox<Rect>(Call(t, "get_rect"));
        if (!rect.Valid()) {
            return {};
        }
        if (resting) {
            const V3 position = Unbox<V3>(Call(t, "get_localPosition"));
            t = Call(t, "get_parent");
            if (!Alive(t)) {
                return {};
            }
            rect.x += position.x;
            rect.y += position.y;
        }
        V2 lo{};
        V2 hi{};
        if (!CanvasPoint(canvas.Get(), target, t, {rect.x, rect.y, 0.0f}, parent, lo) ||
            !CanvasPoint(canvas.Get(), target, t, {rect.Right(), rect.Top(), 0.0f}, parent, hi)) {
            return {};
        }
        return {lo.x, lo.y, hi.x - lo.x, hi.y - lo.y};
    }
};

struct ScreenScene final : vs::Scene, Bubble {
    Page page = Page::Other;
    GcRef presenter;
    GcRef view;
    GcRef content;
    GcRef canvas;
    GcRef model;
    GcRef character;
    GcRef fade;
    Control first;
    Control second;
    Control tabs;
    Control hint;
    Layout::CostumePlacement costume;
    Layout::Anchor loginAnchor{};
    Rect loginArea{};
    Clock::time_point nextCheck{};
    std::string screenClass;
    std::string lastArrangeKey;
    std::string lastDisplayKey;

    [[nodiscard]] bool Enabled() const override { return IsPageEnabled(page); }
    [[nodiscard]] bool Accepts(std::string_view cue, void*) const override { return Layout::Matches(page, cue); }

    void Hide() override {
        SetVisible(false);
        if (page == Page::Costume) {
            costume = {};
            hasPosition = false;
        }
    }

    void Detach() {
        Playback().Leave(*this);
        Release();
        presenter.Set();
        view.Set();
        content.Set();
        canvas.Set();
        model.Set();
        character.Set();
        fade.Set();
        first = {};
        second = {};
        tabs = {};
        hint = {};
        costume = {};
        page = Page::Other;
        loginAnchor = {};
        loginArea = {};
        uiFailed = false;
        rebuild = false;
        nextCheck = {};
        screenClass.clear();
        activeCue.clear();
        lastArrangeKey.clear();
        lastDisplayKey.clear();
    }

    void Bind(const Foreground& fg) {
        void* current = Field<void*>(fg.screen, "_view");
        if (presenter.Get() == fg.screen && view.Get() == current && !uiFailed && IsCurrent(fg)) {
            return;
        }
        Detach();
        page = fg.page;
        presenter.Set(fg.screen);
        view.Set(current);
        screenClass = SafeClassName(fg.screen);
        const auto& home = Data();
        fontSize = home.fontSize;
        textPadding = home.textPadding;
        minBubbleWidth = home.minBubbleWidth;
        bubbleWidth = home.bubbleWidth;
        Il2CppObject* parent = Call(current, "get_ContentRoot");
        content.Set(parent);
        canvas.Set(RootCanvas(parent));
        if (page == Page::Dearness || page == Page::Costume) {
            model.Set(Field<void*>(fg.screen, "_model"));
            character.Set(Call(model.Get(), "get_Character"));
        }
        switch (page) {
            case Page::Dearness:
            case Page::Costume: {
                void* footer = Field<void*>(Field<void*>(fg.scene, "_footerPresenter"), "_view");
                second.Bind(Field<void*>(footer, "_backButtonRoot"), Field<void*>(footer, "_backButton"));
                if (page == Page::Dearness) {
                    first.Bind(Field<void*>(current, "_goProduceButton"), Field<void*>(current, "_goProduceButtonView"));
                } else {
                    first.Bind(Field<void*>(current, "_setButton"));
                    void* group = Field<void*>(Field<void*>(current, "_selectTab"), "_tabButtonGroup");
                    tabs.Bind(Field<void*>(group, "_firstTabButton"), group);
                    fade.Set(Field<void*>(current, "_uiCanvasGroup"));
                }
                break;
            }
            case Page::Schedule: {
                void* header = Field<void*>(Field<void*>(fg.scene, "_header"), "_view");
                first.Bind(Field<void*>(header, "_headerRemainWeekRoot"));
                second.Bind(Field<void*>(current, "_starGaugeRoot"));
                hint.Bind(Field<void*>(current, "_characterTalkBase"));
                fade.Set(Field<void*>(current, "_contentCanvasGroup"));
                break;
            }
            case Page::Login: {
                first.Bind(Field<void*>(
                    current,
                    ClassName(current) == "DailyLoginBonusScreenView" ? "_title" : "_eventLoginBonusTitle"
                ));
                void* reward = Field<void*>(current, "_loginBonusGetView");
                second.Bind(reward, Field<void*>(reward, "_canvasGroup"));
                break;
            }
            default:
                break;
        }
    }

    const char* CurrentFailureReason(const Foreground& fg) const {
        if (fg.page != page) {
            return "page_mismatch";
        }
        if (!fg.screen) {
            return fg.lookupReason ? fg.lookupReason : "screen_null";
        }
        if (fg.screen != presenter.Get()) {
            return "presenter_mismatch";
        }
        if (!InHierarchy(view.Get())) {
            return "view_not_in_hierarchy";
        }
        if (!Alive(content.Get())) {
            return "content_dead";
        }
        if (!Alive(canvas.Get())) {
            return "canvas_dead";
        }
        if (model.Get() && Call(model.Get(), "get_Character") != character.Get()) {
            return "character_changed";
        }
        if (page == Page::Schedule) {
            if (Field<bool>(fg.screen, "_isStepDeciding")) {
                return "schedule_step_deciding";
            }
            if (Field<bool>(fg.screen, "_isStepDecided")) {
                return "schedule_step_decided";
            }
        }
        return nullptr;
    }

    bool IsCurrent(const Foreground& fg) const {
        return CurrentFailureReason(fg) == nullptr;
    }

    bool Prepare() override {
        if (!Alive(content.Get())) {
            return false;
        }
        if (!Alive(root.Get())) {
            BuildBubble(*this, content.Get(), page);
        }
        return true;
    }

    float FollowFade() override {
        if (!Alive(root.Get()) || !Alive(opacity.Get())) {
            return -1.0f;
        }
        if (!Alive(fade.Get())) {
            return page == Page::Costume ? -1.0f : 1.0f;
        }
        float alpha = Unbox<float>(Call(fade.Get(), "get_alpha"));
        if (!std::isfinite(alpha)) {
            return -1.0f;
        }
        alpha = std::clamp(alpha, 0.0f, 1.0f);
        if (page == Page::Costume) {
            costume.SetUiVisible(alpha >= 0.999f && InHierarchy(fade.Get()));
            if (!costume.visible && hasPosition) {
                Hide();
            }
            return costume.visible ? 1.0f : 0.0f;
        }
        if (alpha != lastOpacity) {
            Call(opacity.Get(), "set_alpha", {&alpha});
            lastOpacity = alpha;
        }
        return alpha;
    }

    void LogArrangeFailure(
        const char* reason,
        Rect area,
        Rect firstRect,
        Rect secondRect,
        float bottomY,
        bool hasBottom,
        float limit
    ) {
        try {
            const std::string key = std::string(PageName(page)) + ":" + screenClass + ":" + reason;
            if (key == lastArrangeKey) {
                return;
            }
            lastArrangeKey = key;
            if (ShouldLogKey(Diag().arrangeFailCount, kMaxDiagLogs, std::string("arr:") + key)) {
                engine_log::InfoFmt(
                    "[HomeVoice] arrange skipped page={} screen={} cue={} reason={} area={} first={} second={} bottomY={} bottomOk={} limit={:.1f}",
                    PageName(page),
                    screenClass,
                    activeCue,
                    reason,
                    FormatRect(area),
                    FormatRect(firstRect),
                    FormatRect(secondRect),
                    hasBottom ? bottomY : 0.0f,
                    static_cast<int>(hasBottom),
                    limit
                );
            }
        } catch (...) {
        }
    }

    Layout::Anchor Position(Rect area, Rect& outFirst, Rect& outSecond, float& outBottomY, bool& outHasBottom) {
        outFirst = {};
        outSecond = {};
        outBottomY = 0.0f;
        outHasBottom = false;
        void* parent = content.Get();
        void* target = canvas.Get();
        const float margin = fontSize * 0.5f;
        if (page == Page::Login) {
            if (loginAnchor.limit > 0 && area.x == loginArea.x && area.y == loginArea.y &&
                area.width == loginArea.width && area.height == loginArea.height) {
                return loginAnchor;
            }
            loginArea = area;
            outFirst = first.Bounds(parent, target, true);
            outSecond = second.Bounds(parent, target, true);
            loginAnchor = Layout::Login(area, outFirst, outSecond);
            return loginAnchor;
        }
        outFirst = first.Bounds(parent, target);
        outSecond = second.Bounds(parent, target);
        if (page == Page::Dearness || page == Page::Costume) {
            V2 bottom{};
            if (!ScreenToContent(target, parent, {0.0f, 0.0f}, bottom)) {
                return {};
            }
            outBottomY = bottom.y;
            outHasBottom = true;
            if (page == Page::Dearness) {
                return Layout::Dearness(area, outFirst, outSecond, bottom.y);
            }
            return Layout::Costume(area, outFirst, outSecond, tabs.Bounds(parent, target), bottom.y);
        }
        const Rect teacher = hint.Bounds(parent, target);
        return Layout::Schedule(area, outFirst, outSecond, teacher, margin);
    }

    bool Arrange() {
        if (page == Page::Costume && !costume.visible) {
            LogArrangeFailure("costume_ui_hidden", {}, {}, {}, 0.0f, false, 0.0f);
            return false;
        }
        const Rect area = Unbox<Rect>(Call(content.Get(), "get_rect"));
        if (!area.Valid()) {
            LogArrangeFailure("invalid_area", area, {}, {}, 0.0f, false, 0.0f);
            return false;
        }
        Rect firstRect{};
        Rect secondRect{};
        float bottomY = 0.0f;
        bool hasBottom = false;
        const Layout::Anchor pos = Position(area, firstRect, secondRect, bottomY, hasBottom);
        if (pos.limit <= 0.0f) {
            const char* reason = "anchor_empty";
            if ((page == Page::Dearness || page == Page::Costume) && !hasBottom) {
                reason = "screen_to_content_failed";
            } else if (!firstRect.Valid()) {
                reason = "first_rect_invalid";
            } else if (!secondRect.Valid() && page != Page::Schedule) {
                reason = "second_rect_invalid";
            } else if ((page == Page::Dearness || page == Page::Costume) && (secondRect.y - bottomY) < 0.0f) {
                reason = "footer_gap_negative";
            }
            LogArrangeFailure(reason, area, firstRect, secondRect, bottomY, hasBottom, pos.limit);
            return false;
        }
        if (page == Page::Costume && !costume.Ready(pos, hasPosition)) {
            LogArrangeFailure("costume_settling", area, firstRect, secondRect, bottomY, hasBottom, pos.limit);
            return false;
        }
        if (!MeasureSubtitle(*this, pos.limit)) {
            LogArrangeFailure("measure_failed", area, firstRect, secondRect, bottomY, hasBottom, pos.limit);
            return false;
        }
        const float height = std::ceil((std::max)(fontSize, textHeight) + textPadding.y);
        if (!PlaceBubble(*this, Call(root.Get(), "get_transform"), area, pos.Box(currentBubbleWidth, height))) {
            LogArrangeFailure("place_failed", area, firstRect, secondRect, bottomY, hasBottom, pos.limit);
            return false;
        }
        lastArrangeKey.clear();
        return true;
    }

    bool Display(const std::string& subtitle) override {
        SetCaption(subtitle);
        if (!Arrange()) {
            return false;
        }
        SetMessage(subtitle);
        try {
            const std::string dispKey = std::string(PageName(page)) + ":" + screenClass + ":" + activeCue;
            if (dispKey != lastDisplayKey) {
                lastDisplayKey = dispKey;
                if (ShouldLogKey(Diag().screenDisplayedCount, kMaxDiagLogs, std::string("sdisp:") + dispKey)) {
                    engine_log::InfoFmt(
                        "[HomeVoice] screen bubble displayed page={} screen={} cue={} box={}",
                        PageName(page),
                        screenClass,
                        activeCue,
                        FormatRect(positionedBox)
                    );
                }
            }
        } catch (...) {
        }
        return true;
    }

    void Reposition() override {
        const bool previous = hasPosition;
        const bool placed = Arrange();
        if (placed != previous) {
            SetVisible(placed);
        }
        if (!placed) {
            hasPosition = false;
        }
    }
};

ScreenScene& Extra() {
    static ScreenScene* scene = new ScreenScene;
    return *scene;
}

Layout::ScheduleTap scheduleTap;
Layout::Viewport viewportState;

void PlayOnScreen(HomeScene& home, Event& event) {
    auto& playback = Playback();
    if (!playback.catalog.showCueWhenMissing && !playback.catalog.lines.contains(event.cue)) {
        if (ShouldLogKey(Diag().missingCueCount, kMaxMinorDiagLogs, std::string("miss:") + event.cue)) {
            engine_log::InfoFmt("[HomeVoice] cue not in catalog (showCueWhenMissing=0): {}", event.cue);
        }
        if (Layout::Matches(Page::Schedule, event.cue)) {
            scheduleTap = {};
        }
        playback.Stop(event.object.Get());
        return;
    }
    Foreground fg;
    try {
        fg = CurrentScreen();
    } catch (const std::exception& error) {
        if (!Diag().warnScreenLookup.exchange(true, std::memory_order_relaxed)) {
            engine_log::ErrorFmt("[VoiceSubtitle] screen lookup: {}", error.what());
        }
        if (home.shown) {
            fg.page = Page::Home;
        }
    }
    ScreenScene& extra = Extra();
    if (fg.page != Page::Schedule || !IsPageEnabled(Page::Schedule)) {
        scheduleTap = {};
    }
    if (!IsPageEnabled(fg.page)) {
        const std::string sceneCls = SafeClassName(fg.scene);
        const std::string screenCls = SafeClassName(fg.screen);
        const std::string key = std::string("dis:") + sceneCls + ":" + screenCls + ":" + PageName(fg.page) + ":" +
                                (fg.lookupReason ? fg.lookupReason : "ok");
        if (ShouldLogKey(Diag().dropDisabledCount, kMaxDiagLogs, key)) {
            engine_log::InfoFmt(
                "[HomeVoice] cue dropped on disabled/other page={}({}) scene={} screen={} lookup={} homeShown={} cue={}",
                PageName(fg.page),
                static_cast<int>(fg.page),
                sceneCls,
                screenCls,
                fg.lookupReason ? fg.lookupReason : "ok",
                static_cast<int>(home.shown),
                event.cue
            );
        }
        playback.Stop(event.object.Get());
        return;
    }
    if (fg.page == Page::Home && home.shown) {
        home.activeCue = event.cue;
        playback.Enter(home);
    } else {
        const bool cueMatches = Layout::Matches(fg.page, event.cue);
        const bool tapOk = (fg.page != Page::Schedule) || scheduleTap.Consume(fg.screen, event.cue, event.time);
        if (!cueMatches || !tapOk) {
            const std::string sceneCls = SafeClassName(fg.scene);
            const std::string screenCls = SafeClassName(fg.screen);
            const std::string key = std::string("unm:") + screenCls + ":" + PageName(fg.page) + ":" +
                                    (cueMatches ? "tap" : "cue");
            if (ShouldLogKey(Diag().dropUnmatchedCount, kMaxDiagLogs, key)) {
                engine_log::InfoFmt(
                    "[HomeVoice] cue did not match page={}({}) scene={} screen={} cueMatch={} tapOk={} homeShown={} cue={}",
                    PageName(fg.page),
                    static_cast<int>(fg.page),
                    sceneCls,
                    screenCls,
                    static_cast<int>(cueMatches),
                    static_cast<int>(tapOk),
                    static_cast<int>(home.shown),
                    event.cue
                );
            }
            playback.Stop(event.object.Get());
            return;
        }
        try {
            extra.Bind(fg);
            if (const char* reason = extra.CurrentFailureReason(fg)) {
                const std::string key = std::string("ncur:play:") + extra.screenClass + ":" + reason;
                if (ShouldLogKey(Diag().notCurrentCount, kMaxDiagLogs, key)) {
                    engine_log::InfoFmt(
                        "[HomeVoice] screen not current after Bind page={} screen={} reason={} cue={}",
                        PageName(fg.page),
                        extra.screenClass,
                        reason,
                        event.cue
                    );
                }
                extra.Detach();
                return;
            }
            extra.activeCue = event.cue;
            playback.Enter(extra);
            extra.rebuild = !Alive(extra.root.Get());
        } catch (const std::exception& error) {
            engine_log::ErrorFmt("[VoiceSubtitle] screen bind: {}", error.what());
            extra.Detach();
            return;
        }
    }
    playback.Play(std::move(event.object), event.actor.Get(), event.cue);
}

bool RefreshScreen(Clock::time_point now) {
    ScreenScene& extra = Extra();
    auto& playback = Playback();
    if (extra.page != Page::Other) {
        const char* detachReason = nullptr;
        if (!playback.IsActive(extra)) {
            detachReason = "not_active";
        } else if (extra.uiFailed) {
            detachReason = "ui_failed";
        } else {
            detachReason = extra.CurrentFailureReason(CurrentScreen());
        }
        if (detachReason) {
            const std::string key = std::string("det:") + extra.screenClass + ":" + detachReason;
            if (ShouldLogKey(Diag().detachCount, kMaxDiagLogs, key)) {
                engine_log::InfoFmt(
                    "[HomeVoice] screen detached page={} screen={} reason={} cue={}",
                    PageName(extra.page),
                    extra.screenClass,
                    detachReason,
                    extra.activeCue
                );
            }
            if (scheduleTap.screen == extra.presenter.Get()) {
                scheduleTap = {};
            }
            extra.Detach();
        }
    }
    extra.nextCheck = now + std::chrono::milliseconds(250);
    if (!playback.HasVoice()) {
        return false;
    }
    if (!metaCache.screenWidth) {
        metaCache.screenWidth = FindMethodInHierarchy(Core("Screen"), "get_width", 0);
    }
    if (!metaCache.screenHeight) {
        metaCache.screenHeight = FindMethodInHierarchy(Core("Screen"), "get_height", 0);
    }
    const bool resizing = viewportState.Update(
        Unbox<int>(Invoke(metaCache.screenWidth, nullptr)),
        Unbox<int>(Invoke(metaCache.screenHeight, nullptr)),
        now
    );
    return resizing || (extra.page == Page::Costume && !extra.hasPosition);
}

void ApplyEvents(HomeScene& scene, std::deque<Event> events) {
    auto& playback = Playback();
    for (auto& event : events) {
        switch (event.kind) {
            case EventKind::ViewReady: {
                const int page = event.page < 0 ? kHomeSlot : event.page;
                if (page >= 4) {
                    break;
                }
                const auto idx = static_cast<size_t>(page);
                if (scene.views[idx].Get() != event.object.Get()) {
                    if (page == scene.page || page == kHomeSlot) {
                        playback.Interrupt(scene);
                        scene.ReleaseLayout();
                        scene.rebuild = true;
                        scene.buildDeferred = true;
                        scene.uiFailed = false;
                    }
                    scene.views[idx] = std::move(event.object);
                }
                if (!scene.root.Get()) {
                    scene.rebuild = true;
                    scene.buildDeferred = true;
                }
                break;
            }
            case EventKind::ActorReady: {
                if (event.page < 0 || event.page >= 4) {
                    break;
                }
                auto& actor = scene.actors[static_cast<size_t>(event.page)];
                if (event.page == scene.page && actor.Get() != event.object.Get()) {
                    playback.Interrupt(scene);
                }
                actor = std::move(event.object);
                scene.buildDeferred = true;
                break;
            }
            case EventKind::PageShown: {
                const int page = event.page < 0 ? kHomeSlot : event.page;
                if (page >= 4) {
                    break;
                }
                if (scene.page != page) {
                    playback.Interrupt(scene);
                    scene.ReleaseLayout();
                    scene.page = page;
                    scene.rebuild = true;
                    scene.uiFailed = false;
                }
                scene.buildDeferred = true;
                scene.shown = true;
                playback.Enter(scene);
                break;
            }
            case EventKind::PageHidden:
                if (event.page >= 0 && event.page != scene.page) {
                    break;
                }
                if (event.page < 0) {
                    scene.uiHidden = false;
                }
                scene.shown = false;
                playback.Leave(scene);
                break;
            case EventKind::ScreenDestroyed:
                scene.shown = false;
                playback.Leave(scene);
                scene.ReleaseLayout();
                for (auto& view : scene.views) {
                    view.Set();
                }
                for (auto& actor : scene.actors) {
                    actor.Set();
                }
                scene.nativeTemplate.Set();
                scene.rebuild = false;
                scene.uiHidden = false;
                scene.uiFailed = false;
                break;
            case EventKind::UiHidden:
            case EventKind::UiRestored:
                playback.SetHidden(scene, event.kind == EventKind::UiHidden);
                break;
            case EventKind::DialogueStarted:
            case EventKind::DialogueStopped:
                scheduleTap = {};
                playback.NativeDialogue(event.object.Get(), event.kind == EventKind::DialogueStarted);
                break;
            case EventKind::ScheduleTapped:
                if (IsPageEnabled(Page::Schedule)) {
                    scheduleTap.Arm(event.object.Get(), event.time);
                } else {
                    scheduleTap = {};
                }
                break;
            case EventKind::Played:
                PlayOnScreen(scene, event);
                break;
            case EventKind::Stopped:
                playback.Stop(event.object.Get());
                break;
        }
    }
}

void Tick() {
    if (!listening.load(std::memory_order_acquire) || inTick ||
        Inbox().mainThread.load(std::memory_order_relaxed) != CurrentThreadIdValue()) {
        return;
    }
    ApplyPendingCatalogOnMainThread();
    if (scheduleTap.screen && !IsPageEnabled(Page::Schedule)) {
        scheduleTap = {};
    }
    auto& playback = Playback();
    const bool queued = Inbox().queued.load(std::memory_order_acquire);
    if (!queued && !playback.NeedsTick() &&
        (Extra().page == Page::Other || Clock::now() < Extra().nextCheck)) {
        return;
    }
    inTick = true;
    struct ExitTick {
        ~ExitTick() { inTick = false; }
    } exitTick;

    const Clock::time_point now = Clock::now();
    if (now < nextTickTime) {
        return;
    }
    nextTickTime = now + std::chrono::milliseconds(16);
    try {
        if (queued) {
            ApplyEvents(Data(), TakeEvents());
        }
        const bool resizing = RefreshScreen(now);
        playback.Tick(now, queued || resizing, [](void* player) {
            return !Alive(player) || (isEndOrStop && Unbox<bool>(Invoke(isEndOrStop, player)));
        });
        if (playback.IsActive(Data())) Data().CheckGlass();
        else if (playback.IsActive(Extra())) Extra().CheckGlass();
    } catch (const std::exception& error) {
        engine_log::ErrorFmt("[VoiceSubtitle] UI error: {}", error.what());
        playback.Fail();
    } catch (...) {
        engine_log::Error("[VoiceSubtitle] UI error: unknown exception");
        playback.Fail();
    }
}

void FrameUpdate() {
    if (!listening.load(std::memory_order_acquire)) {
        return;
    }
    if (!Inbox().mainThread.load(std::memory_order_relaxed)) {
        Inbox().mainThread.store(CurrentThreadIdValue(), std::memory_order_relaxed);
    }
    Tick();
}

// --- Hook detours & originals ---

using VoidFn = void (*)(void*, const MethodInfo*);
using ToggleFn = void (*)(void*, bool, int32_t, const MethodInfo*);
using FreeLookFn = void (*)(void*, bool, const MethodInfo*);
using PlayWithFn = void (*)(void*, void*, bool, const MethodInfo*);
using PlayedFn = void (*)(void*, Il2CppString*, const MethodInfo*);

VoidFn actorLateUpdateOrig = nullptr;
VoidFn qualityUpdateOrig = nullptr;
VoidFn viewInitializeOrig = nullptr;
VoidFn actorLoadOrig = nullptr;
VoidFn topActorLoadOrig = nullptr;
VoidFn screenDestroyOrig = nullptr;
VoidFn screenInactiveOrig = nullptr;
VoidFn scheduleTapOrig = nullptr;
VoidFn visitStartOrig = nullptr;
VoidFn visitEndOrig = nullptr;
ToggleFn pageToggleOrig = nullptr;
FreeLookFn freeLookOrig = nullptr;
VoidFn playOrig = nullptr;
VoidFn stopOrig = nullptr;
VoidFn resetOrig = nullptr;
PlayWithFn playWithOrig = nullptr;
PlayedFn playedOrig = nullptr;

void ActorLateUpdateHook(void* self, const MethodInfo* method) {
    actorLateUpdateOrig(self, method);
    try {
        Tick();
    } catch (const std::exception& error) {
        WarnOnce(Diag().warnActorLateUpdate, "ActorLateUpdateHook", error.what());
    } catch (...) {
        WarnOnce(Diag().warnActorLateUpdate, "ActorLateUpdateHook", "unknown exception");
    }
}

void QualityUpdateHook(void* self, const MethodInfo* method) {
    qualityUpdateOrig(self, method);
    try {
        FrameUpdate();
    } catch (const std::exception& error) {
        WarnOnce(Diag().warnQualityUpdate, "QualityUpdateHook", error.what());
    } catch (...) {
        WarnOnce(Diag().warnQualityUpdate, "QualityUpdateHook", "unknown exception");
    }
}

void ScheduleTapHook(void* self, const MethodInfo* method) {
    if (listening.load(std::memory_order_acquire)) {
        try {
            Post(Event(EventKind::ScheduleTapped, self));
        } catch (const std::exception& error) {
            WarnOnce(Diag().warnScheduleTap, "ScheduleTapHook", error.what());
        } catch (...) {
            WarnOnce(Diag().warnScheduleTap, "ScheduleTapHook", "unknown exception");
        }
    }
    scheduleTapOrig(self, method);
}

void ViewInitializeHook(void* self, const MethodInfo* method) {
    viewInitializeOrig(self, method);
    if (!listening.load(std::memory_order_acquire)) {
        return;
    }
    try {
        const int page = PageOf(self);
        if (page < 0) {
            return;
        }
        Inbox().mainThread.store(CurrentThreadIdValue(), std::memory_order_relaxed);
        Post(Event(EventKind::ViewReady, self, nullptr, {}, page));
    } catch (const std::exception& error) {
        WarnOnce(Diag().warnViewInit, "ViewInitializeHook", error.what());
    } catch (...) {
        WarnOnce(Diag().warnViewInit, "ViewInitializeHook", "unknown exception");
    }
}

void PageToggleHook(void* self, bool shown, int32_t direction, const MethodInfo* method) {
    pageToggleOrig(self, shown, direction, method);
    if (!listening.load(std::memory_order_acquire)) {
        return;
    }
    try {
        const int page = PageOf(self);
        if (page >= 0) {
            if (shown) {
                Post(Event(EventKind::ViewReady, self, nullptr, {}, page));
            }
            Post(Event(shown ? EventKind::PageShown : EventKind::PageHidden, nullptr, nullptr, {}, page));
        } else if (shown) {
            Post(Event(EventKind::PageHidden));
        }
    } catch (const std::exception& error) {
        WarnOnce(Diag().warnPageToggle, "PageToggleHook", error.what());
    } catch (...) {
        WarnOnce(Diag().warnPageToggle, "PageToggleHook", "unknown exception");
    }
}

void CaptureVisit(void* self, const char* phase) {
    try {
        if (!Data().getCurrentPage) {
            return;
        }
        Il2CppObject* presenter = Invoke(Data().getCurrentPage, self);
        void* view = Field<void*>(presenter, "_view");
        const int page = PageOf(view);
        if (page >= 0) {
            Inbox().mainThread.store(CurrentThreadIdValue(), std::memory_order_relaxed);
            Post(Event(EventKind::ViewReady, view, nullptr, {}, page));
            Post(Event(EventKind::PageShown, nullptr, nullptr, {}, page));
        } else {
            Post(Event(EventKind::PageHidden));
        }
    } catch (const std::exception& error) {
        engine_log::ErrorFmt("[HomeVoice] screen visit error phase={}: {}", phase, error.what());
    } catch (...) {
        engine_log::ErrorFmt("[HomeVoice] screen visit error phase={}: unknown exception", phase);
    }
}

void VisitStartHook(void* self, const MethodInfo* method) {
    visitStartOrig(self, method);
    if (!listening.load(std::memory_order_acquire)) {
        return;
    }
    CaptureVisit(self, "start");
}

void VisitEndHook(void* self, const MethodInfo* method) {
    visitEndOrig(self, method);
    if (!listening.load(std::memory_order_acquire)) {
        return;
    }
    CaptureVisit(self, "end");
}

void LeavePage(bool destroy) noexcept {
    if (!listening.load(std::memory_order_acquire)) {
        return;
    }
    try {
        Post(Event(destroy ? EventKind::ScreenDestroyed : EventKind::PageHidden));
    } catch (const std::exception& error) {
        WarnOnce(Diag().warnLeavePage, "LeavePage", error.what());
    } catch (...) {
        WarnOnce(Diag().warnLeavePage, "LeavePage", "unknown exception");
    }
}

void ScreenInactiveHook(void* self, const MethodInfo* method) {
    LeavePage(false);
    screenInactiveOrig(self, method);
}

void ScreenDestroyHook(void* self, const MethodInfo* method) {
    LeavePage(true);
    screenDestroyOrig(self, method);
}

void FreeLookHook(void* self, bool enabled, const MethodInfo* method) {
    if (listening.load(std::memory_order_acquire)) {
        try {
            Post(Event(enabled ? EventKind::UiHidden : EventKind::UiRestored));
        } catch (const std::exception& error) {
            WarnOnce(Diag().warnFreeLook, "FreeLookHook", error.what());
        } catch (...) {
            WarnOnce(Diag().warnFreeLook, "FreeLookHook", "unknown exception");
        }
    }
    freeLookOrig(self, enabled, method);
}

void CaptureActor(void* self) {
    if (!listening.load(std::memory_order_acquire)) {
        return;
    }
    try {
        const int page = PageOf(self);
        if (page < 0 || !Data().getActor) {
            return;
        }
        Il2CppObject* actor = Invoke(Data().getActor, self);
        Post(Event(EventKind::ActorReady, actor, nullptr, {}, page));
    } catch (const std::exception& error) {
        engine_log::ErrorFmt("[HomeVoice] actor error: {}", error.what());
    } catch (...) {
        engine_log::Error("[HomeVoice] actor error: unknown exception");
    }
}

void ActorLoadHook(void* self, const MethodInfo* method) {
    actorLoadOrig(self, method);
    CaptureActor(self);
}

void TopActorLoadHook(void* self, const MethodInfo* method) {
    topActorLoadOrig(self, method);
    CaptureActor(self);
}

void PlayWithHook(void* self, void* actor, bool lipSync, const MethodInfo* method) {
    vs::PlayScope scope(self, actor);
    playWithOrig(self, actor, lipSync, method);
}

void PlayHook(void* self, const MethodInfo* method) {
    vs::PlayScope scope(self);
    playOrig(self, method);
}

void PlayedHook(void* self, Il2CppString* cueName, const MethodInfo* method) {
    const auto context = vs::playing;
    if (cueName && listening.load(std::memory_order_acquire) &&
        Config::IsEnabled() && Config::BubbleSubtitles()) {
        try {
            std::string cue = Il2Cpp::ManagedStringToUtf8(cueName);
            if (vs::IsVoice(cue)) {
                if (context.player) {
                    Post(Event(EventKind::Played, context.player, context.actor, std::move(cue)));
                } else if (ShouldLogKey(Diag().playedWithoutPlayerCount, kMaxMinorDiagLogs, std::string("nop:") + cue)) {
                    engine_log::WarnFmt("[HomeVoice] OnSoundPlayed fired outside Play/PlayWith scope: {}", cue);
                }
            }
        } catch (const std::exception& error) {
            WarnOnce(Diag().warnPlayed, "PlayedHook", error.what());
        } catch (...) {
            WarnOnce(Diag().warnPlayed, "PlayedHook", "unknown exception");
        }
    }
    playedOrig(self, cueName, method);
}

void RequestStop(void* player) noexcept {
    if (player && listening.load(std::memory_order_acquire)) {
        try {
            Post(Event(EventKind::Stopped, player));
        } catch (const std::exception& error) {
            WarnOnce(Diag().warnRequestStop, "RequestStop", error.what());
        } catch (...) {
            WarnOnce(Diag().warnRequestStop, "RequestStop", "unknown exception");
        }
    }
}

void StopHook(void* self, const MethodInfo* method) {
    RequestStop(self);
    stopOrig(self, method);
}

void ResetHook(void* self, const MethodInfo* method) {
    RequestStop(self);
    resetOrig(self, method);
}

template <typename Fn>
bool InstallOne(
    const char* hookName,
    Il2CppClass* klass,
    const char* methodName,
    int argCount,
    Fn detour,
    Fn& originalOut,
    int& installedCount
) {
    try {
        const MethodInfo* method = FindMethodInHierarchy(klass, methodName, argCount);
        void* target = Il2Cpp::MethodPointer(method);
        if (!target) {
            throw std::runtime_error("methodPointer is null");
        }
        const int32_t status = HookBridge::RegisterTargetHook(
            hookName,
            target,
            reinterpret_cast<void*>(detour),
            reinterpret_cast<void**>(&originalOut)
        );
        if (status != GKM_PLUGIN_OK || !originalOut) {
            throw std::runtime_error("RegisterTargetHook status=" + std::to_string(status));
        }
        ++installedCount;
        return true;
    } catch (const std::exception& error) {
        engine_log::ErrorFmt("[HomeVoice] hook failed {}: {}", hookName, error.what());
        return false;
    }
}

// LOCAL PATCH: Fallback search under local-files/ if home_voice_subtitles.json was relocated.
std::filesystem::path FindSubtitleConfigPath(const std::filesystem::path& localFilesDir) {
    const std::array<std::filesystem::path, 4> candidates{{
        localFilesDir / "genericTrans" / "genericTrans" / "lyrics" / "home_voice_subtitles.json",
        localFilesDir / "genericTrans" / "lyrics" / "home_voice_subtitles.json",
        localFilesDir / "lyrics" / "home_voice_subtitles.json",
        localFilesDir / "home_voice_subtitles.json",
    }};
    std::error_code ec;
    for (const auto& candidate : candidates) {
        if (std::filesystem::is_regular_file(candidate, ec) && !ec) {
            return candidate;
        }
        ec.clear();
    }
    if (!std::filesystem::is_directory(localFilesDir, ec) || ec) {
        return {};
    }
    for (std::filesystem::recursive_directory_iterator it(
             localFilesDir,
             std::filesystem::directory_options::skip_permission_denied,
             ec
         ),
         end;
         it != end;
         it.increment(ec)) {
        if (ec) {
            break;
        }
        if (it.depth() > 5) {
            it.disable_recursion_pending();
            continue;
        }
        if (it->is_regular_file(ec) && !ec && it->path().filename() == "home_voice_subtitles.json") {
            return it->path();
        }
        ec.clear();
    }
    return {};
}

} // namespace

bool LoadCatalog(
    const std::filesystem::path& localFilesDir,
    const GakumasLocal::Vfs::OverlayVfs* vfs
) {
    std::scoped_lock lock(stateMutex);
    auto publish = [](std::shared_ptr<const PendingCatalog> next, uint32_t count, bool loaded) {
        {
            std::scoped_lock clock(catalogMutex);
            pendingCatalog = std::move(next);
            pendingCatalogGen.fetch_add(1, std::memory_order_release);
        }
        catalogLoaded = loaded;
        catalogLineCount.store(count, std::memory_order_relaxed);
    };

    try {
        std::string rawJson;
        if (vfs) {
            constexpr std::array<std::string_view, 4> kVfsCandidates{{
                "genericTrans/genericTrans/lyrics/home_voice_subtitles.json",
                "genericTrans/lyrics/home_voice_subtitles.json",
                "lyrics/home_voice_subtitles.json",
                "home_voice_subtitles.json",
            }};
            bool loaded = false;
            for (const auto& rel : kVfsCandidates) {
                if (vfs->ReadFile(rel, rawJson)) {
                    loaded = true;
                    break;
                }
            }
            if (!loaded) {
                const std::string found = vfs->FindFileByName("home_voice_subtitles.json", 5);
                if (found.empty() || !vfs->ReadFile(found, rawJson)) {
                    publish(nullptr, 0u, false);
                    return false;
                }
            }
        } else {
            const std::filesystem::path path = FindSubtitleConfigPath(localFilesDir);
            if (path.empty()) {
                publish(nullptr, 0u, false);
                return false;
            }
            std::ifstream stream(path, std::ios::binary);
            if (!stream) {
                publish(nullptr, 0u, false);
                return false;
            }
            rawJson.assign((std::istreambuf_iterator<char>(stream)), std::istreambuf_iterator<char>());
        }
        const auto config = nlohmann::json::parse(rawJson);
        if (!config.value("enabled", true)) {
            engine_log::Info("[HomeVoice] disabled by home_voice_subtitles.json enabled=false");
            publish(nullptr, 0u, false);
            return false;
        }
        auto next = std::make_shared<PendingCatalog>();
        next->catalog.Load(config);
        next->fontSize = config.value("fontSize", 32.0f);
        if (config.contains("textPadding")) {
            const auto& padding = config.at("textPadding");
            next->textPadding = {padding.at(0).get<float>(), padding.at(1).get<float>()};
        }
        if (!std::isfinite(next->fontSize) || next->fontSize <= 0.0f ||
            !std::isfinite(next->textPadding.x) || !std::isfinite(next->textPadding.y) ||
            next->textPadding.x < 0.0f || next->textPadding.y < 0.0f) {
            throw std::runtime_error("invalid subtitle fontSize/textPadding");
        }
        next->leftOffset = config.value("leftOffset", 40.0f);
        next->bubbleWidth = config.value("bubbleWidth", 520.0f);
        next->minBubbleWidth = config.value("minBubbleWidth", (std::min)(424.0f, next->bubbleWidth));
        if (!std::isfinite(next->leftOffset) || !std::isfinite(next->minBubbleWidth) ||
            !std::isfinite(next->bubbleWidth) || next->minBubbleWidth <= next->textPadding.x ||
            next->minBubbleWidth > next->bubbleWidth) {
            throw std::runtime_error("invalid subtitle leftOffset/minBubbleWidth/bubbleWidth");
        }
        next->hasLayout = true;
        const size_t lineCount = next->catalog.lines.size();
        const bool showMissing = next->catalog.showCueWhenMissing;
        publish(std::move(next), static_cast<uint32_t>(lineCount), true);
        engine_log::InfoFmt(
            "[HomeVoice] catalog loaded: lines={} showCueWhenMissing={}",
            lineCount,
            static_cast<int>(showMissing)
        );
        return true;
    } catch (const std::exception& error) {
        engine_log::ErrorFmt("[HomeVoice] catalog load error: {}", error.what());
        publish(nullptr, 0u, false);
        return false;
    }
}

int InstallHooks() {
    std::scoped_lock lock(stateMutex);
    if (hooksInstalled) {
        return 0;
    }
    if (!Config::IsEnabled()) {
        return 0;
    }
    if (!Il2Cpp::IsReady()) {
        engine_log::Error("[HomeVoice] cannot install hooks: IL2CPP API not ready");
        return 0;
    }

    int installed = 0;
    try {
        auto& scene = Data();
        Il2CppClass* actorController = FindClassRequired("campus-submodule.Runtime.dll", "Campus.Common", "CampusActorController");
        Il2CppClass* qualityManager = FindClassRequired("campus-submodule.Runtime.dll", "Campus.Common", "CampusQualityManager");
        Il2CppClass* actorBase = FindClassRequired("Assembly-CSharp.dll", "Campus.OutGame", "HomeActorBase");
        Il2CppClass* topActor = FindClassRequired("Assembly-CSharp.dll", "Campus.OutGame", "HomeTopActor");
        Il2CppClass* player = FindClassRequired("campus-submodule.Runtime.dll", "Campus.Common.Sound", "CampusSoundPlayer");
        Il2CppClass* soundManager = FindClassRequired("campus-submodule.Runtime.dll", "Campus.Common", "CampusSoundManager");
        Il2CppClass* pageGroup = FindClassRequired("Assembly-CSharp.dll", "Campus.OutGame", "HomePageGroupPresenter");
        Il2CppClass* viewBase = FindClassRequired("Assembly-CSharp.dll", "Campus.OutGame", "HomePageViewBase");
        Il2CppClass* screen = FindClassRequired("Assembly-CSharp.dll", "Campus.OutGame", "HomeTopScreenPresenter");
        Il2CppClass* freeLookMgr = FindClassRequired("Assembly-CSharp.dll", "Campus.OutGame", "Home3DManager");

        scene.getActor = FindMethodInHierarchy(actorBase, "get_Actor", 0);
        isEndOrStop = FindMethodInHierarchy(player, "IsEndOrStop", 0);
        scene.getCurrentPage = FindMethodInHierarchy(pageGroup, "GetCurrentPage", 0);

        // Tick hooks (actor-present and actorless screens).
        InstallOne("CampusActorController.LateUpdate", actorController, "LateUpdate", 0, ActorLateUpdateHook, actorLateUpdateOrig, installed);
        InstallOne("CampusQualityManager.Update", qualityManager, "Update", 0, QualityUpdateHook, qualityUpdateOrig, installed);

        // Screen lifecycle hooks.
        InstallOne("HomePageViewBase.Initialize", viewBase, "Initialize", 0, ViewInitializeHook, viewInitializeOrig, installed);
        InstallOne("HomePageViewBase.OnToggle", viewBase, "OnToggle", 2, PageToggleHook, pageToggleOrig, installed);
        InstallOne("HomePageGroupPresenter.OnScreenVisitStart", pageGroup, "OnScreenVisitStart", 0, VisitStartHook, visitStartOrig, installed);
        InstallOne("HomePageGroupPresenter.OnScreenVisitEnd", pageGroup, "OnScreenVisitEnd", 0, VisitEndHook, visitEndOrig, installed);
        InstallOne("HomeActorBase.OnLoadEnd", actorBase, "OnLoadEnd", 0, ActorLoadHook, actorLoadOrig, installed);
        InstallOne("HomeTopActor.OnLoadEnd", topActor, "OnLoadEnd", 0, TopActorLoadHook, topActorLoadOrig, installed);
        InstallOne("HomeTopScreenPresenter.OnDestroy", screen, "OnDestroy", 0, ScreenDestroyHook, screenDestroyOrig, installed);
        InstallOne("HomeTopScreenPresenter.OnOpenOutInactive", screen, "OnOpenOutInactive", 0, ScreenInactiveHook, screenInactiveOrig, installed);
        InstallOne("Home3DManager.SetFreeLookEnable", freeLookMgr, "SetFreeLookEnable", 1, FreeLookHook, freeLookOrig, installed);

        // Audio hooks.
        InstallOne("CampusSoundPlayer.PlayWith", player, "PlayWith", 2, PlayWithHook, playWithOrig, installed);
        InstallOne("CampusSoundPlayer.Play", player, "Play", 0, PlayHook, playOrig, installed);
        InstallOne("CampusSoundPlayer.Stop", player, "Stop", 0, StopHook, stopOrig, installed);
        InstallOne("CampusSoundPlayer.ResetState", player, "ResetState", 0, ResetHook, resetOrig, installed);
        InstallOne("CampusSoundManager.OnSoundPlayed", soundManager, "OnSoundPlayed", 1, PlayedHook, playedOrig, installed);

        // Optional schedule tap hook (missing must not disable the other scenes).
        try {
            Il2CppClass* schedule = FindClassRequired("Assembly-CSharp.dll", "Campus.InGame.Schedule", "ScheduleScreenPresenter");
            InstallOne("ScheduleScreenPresenter.OnTapClearSchedule", schedule, "OnTapClearSchedule", 0, ScheduleTapHook, scheduleTapOrig, installed);
        } catch (const std::exception& error) {
            engine_log::ErrorFmt("[VoiceSubtitle] schedule tap unavailable: {}", error.what());
        }

        // NOTE: ADVEngine.OnPlay / ADVEngine.OnStop are NOT hooked here; host forwards them to OnNativeDialogue().
        hooksInstalled = (installed > 0);
        listening.store(hooksInstalled, std::memory_order_release);
        engine_log::InfoFmt("[HomeVoice] installed {} hooks", installed);
    } catch (const std::exception& error) {
        engine_log::ErrorFmt("[HomeVoice] initialization error: {}", error.what());
    }
    return installed;
}

void OnNativeDialogue(void* advEngine, bool started) {
    if (advEngine && listening.load(std::memory_order_acquire)) {
        try {
            Post(Event(started ? EventKind::DialogueStarted : EventKind::DialogueStopped, advEngine));
        } catch (const std::exception& error) {
            WarnOnce(Diag().warnNativeDialogue, "OnNativeDialogue", error.what());
        } catch (...) {
            WarnOnce(Diag().warnNativeDialogue, "OnNativeDialogue", "unknown exception");
        }
    }
}

uint32_t GetCatalogLineCount() noexcept {
    return catalogLineCount.load(std::memory_order_relaxed);
}

void Shutdown() {
    std::scoped_lock lock(stateMutex);
    listening.store(false, std::memory_order_release);

    // Drain and release all queued Event GCHandles first.
    {
        Mailbox& mailbox = Inbox();
        std::scoped_lock mlock(mailbox.mutex);
        mailbox.events.clear();
        mailbox.queued.store(false, std::memory_order_release);
        mailbox.mainThread.store(0, std::memory_order_relaxed);
    }

    auto& playback = Playback();
    auto& home = Data();
    auto& extra = Extra();
    playback.Leave(home);
    playback.Leave(extra);
    home.ReleaseAll();
    extra.Detach();
    extra.nativeTemplate.Set();
    {
        std::scoped_lock clock(catalogMutex);
        pendingCatalog.reset();
        const uint64_t gen = pendingCatalogGen.fetch_add(1, std::memory_order_release) + 1;
        appliedCatalogGen = gen;
    }
    playback.catalog = vs::Catalog{};

    scheduleTap = {};
    viewportState = {};
    Diag().Reset();
    metaCache.Clear();
    isEndOrStop = nullptr;
    nextTickTime = {};
    catalogLoaded = false;
    catalogLineCount.store(0, std::memory_order_relaxed);
    hooksInstalled = false;
    // Keep all 17 *Orig trampolines intact so live detours during process teardown still forward safely.
}

} // namespace GkmLocalization::MirrorHooks::VoiceSubtitle

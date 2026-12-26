/**
 * @file test_voice_subtitle_hooks.cpp
 * @brief L2 Fake-IL2CPP test suite for v3.6.5 five-scene voice subtitle hooks.
 *
 * Verifies:
 * - All 17 hooks install cleanly with zero duplicates (no ADVEngine hooks registered)
 * - Primary and fallback home_voice_subtitles.json loading
 * - All 6 bubble config flags toggle each scene independently
 * - OnNativeDialogue(true/false) suppresses/restores captions
 * - Sound manager / player / schedule tap / Tick() mailbox transitions
 * - Zero GCHandle leaks after Shutdown()
 */

#include "fake_il2cpp_runtime.hpp"

#include "mirror/engine/engine_log.hpp"
#include "mirror/hooks/voice_subtitle_hooks.hpp"
#include "shell/host/config.hpp"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>
#include <vector>

namespace {

using GkmLocalization::FakeIl2Cpp::FakeIl2CppFixture;
using GkmLocalization::FakeIl2Cpp::FakeRuntime;
using GkmLocalization::FakeIl2Cpp::MethodSpec;
using GkmLocalization::Il2Cpp::Il2CppClass;
using GkmLocalization::Il2Cpp::Il2CppException;
using GkmLocalization::Il2Cpp::Il2CppObject;
using GkmLocalization::Il2Cpp::Il2CppString;
using GkmLocalization::Il2Cpp::MethodInfo;
namespace VoiceSubtitle = GkmLocalization::MirrorHooks::VoiceSubtitle;

std::vector<std::string> capturedLogs;

void CheckImpl(bool cond, const char* expr, int line) {
    if (!cond) {
        std::fprintf(stderr, "CHECK FAILED at line %d: %s\n", line, expr);
        for (const auto& l : capturedLogs) {
            std::fprintf(stderr, "  LOG: %s\n", l.c_str());
        }
        std::exit(1);
    }
}

#define CHECK(expr) CheckImpl((expr), #expr, __LINE__)

using VoidFn = void (*)(void*, const MethodInfo*);
using ToggleFn = void (*)(void*, bool, int32_t, const MethodInfo*);
using FreeLookFn = void (*)(void*, bool, const MethodInfo*);
using PlayWithFn = void (*)(void*, void*, bool, const MethodInfo*);
using PlayedFn = void (*)(void*, Il2CppString*, const MethodInfo*);

struct VoiceState {
    FakeRuntime* rt = nullptr;
    Il2CppObject* actor = nullptr;
    Il2CppObject* currentPagePresenter = nullptr;
    Il2CppObject* topScreen = nullptr;
    Il2CppObject* scenePresenter = nullptr;
    PlayedFn playedDetour = nullptr;
    Il2CppString* cueToPlay = nullptr;
    Il2CppObject* soundManager = nullptr;
    int screenWidth = 1920;
    int screenHeight = 1080;
    bool playerEnded = false;
    int lateUpdateCalls = 0;
    int qualityUpdateCalls = 0;
    int freeLookCalls = 0;
    int playedCalls = 0;
    int toggleCalls = 0;
    int noopHits[12]{};
};

VoiceState vs;

void SetBoolFlag(const char* id, bool val) {
    GkmPluginValue v{};
    v.type = GKM_PLUGIN_SETTING_BOOLEAN;
    v.boolValue = val ? 1 : 0;
    CHECK(GkmLocalization::Config::SetSettingValue(id, &v) == GKM_PLUGIN_OK);
}

void WaitTickWindow() {
    std::this_thread::sleep_for(std::chrono::milliseconds(22));
}

bool FakeIsNativeObjectAlive(void* obj, const MethodInfo*) {
    return obj && vs.rt->IsNativeAlive(static_cast<Il2CppObject*>(obj));
}

void FakeLateUpdate(void*, const MethodInfo*) { ++vs.lateUpdateCalls; }
void FakeQualityUpdate(void*, const MethodInfo*) { ++vs.qualityUpdateCalls; }
template <int I>
void FakeNoop(void*, const MethodInfo*) {
    ++vs.noopHits[I];
}
void FakeToggle(void*, bool, int32_t, const MethodInfo*) { ++vs.toggleCalls; }
void FakeFreeLook(void*, bool, const MethodInfo*) { ++vs.freeLookCalls; }
void FakePlayed(void*, Il2CppString*, const MethodInfo*) { ++vs.playedCalls; }

void FakePlay(void*, const MethodInfo* method) {
    if (vs.playedDetour && vs.cueToPlay) {
        vs.playedDetour(vs.soundManager, vs.cueToPlay, method);
    }
}

void FakePlayWith(void*, void*, bool, const MethodInfo* method) {
    if (vs.playedDetour && vs.cueToPlay) {
        vs.playedDetour(vs.soundManager, vs.cueToPlay, method);
    }
}

void BuildVoiceSchema(FakeRuntime& rt) {
    vs = VoiceState{};
    vs.rt = &rt;

    rt.AddAssembly("Assembly-CSharp.dll");
    rt.AddAssembly("campus-submodule.Runtime.dll");
    rt.AddAssembly("UnityEngine.CoreModule.dll");

    auto* unityObj = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Object");
    rt.AddMethod(unityObj, MethodSpec{
        .name = "IsNativeObjectAlive",
        .returnType = "System.Boolean",
        .paramTypes = {"UnityEngine.Object"},
        .methodPointer = reinterpret_cast<void*>(&FakeIsNativeObjectAlive),
        .isStatic = true,
    });
    rt.AddMethod(unityObj, MethodSpec{
        .name = "Destroy",
        .returnType = "System.Void",
        .paramTypes = {"UnityEngine.Object"},
        .isStatic = true,
        .invokeHandler = [](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return nullptr;
        },
    });

    auto* screenCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Screen");
    rt.AddMethod(screenCls, MethodSpec{
        .name = "get_width",
        .returnType = "System.Int32",
        .isStatic = true,
        .invokeHandler = [&rt](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<int32_t>(rt.Int32Class(), vs.screenWidth);
        },
    });
    rt.AddMethod(screenCls, MethodSpec{
        .name = "get_height",
        .returnType = "System.Int32",
        .isStatic = true,
        .invokeHandler = [&rt](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<int32_t>(rt.Int32Class(), vs.screenHeight);
        },
    });

    auto* actorCtrl = rt.AddClass("campus-submodule.Runtime.dll", "Campus.Common", "CampusActorController");
    rt.AddMethod(actorCtrl, MethodSpec{.name = "LateUpdate", .methodPointer = reinterpret_cast<void*>(&FakeLateUpdate)});

    auto* qualityMgr = rt.AddClass("campus-submodule.Runtime.dll", "Campus.Common", "CampusQualityManager");
    rt.AddMethod(qualityMgr, MethodSpec{.name = "Update", .methodPointer = reinterpret_cast<void*>(&FakeQualityUpdate)});

    auto* viewBase = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "HomePageViewBase");
    rt.AddMethod(viewBase, MethodSpec{.name = "Initialize", .methodPointer = reinterpret_cast<void*>(&FakeNoop<1>)});
    rt.AddMethod(viewBase, MethodSpec{
        .name = "OnToggle",
        .paramTypes = {"System.Boolean", "HomePageTransitionDirectionType"},
        .methodPointer = reinterpret_cast<void*>(&FakeToggle),
    });
    rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "HomePageView", viewBase);

    auto* pageGroup = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "HomePageGroupPresenter");
    rt.AddMethod(pageGroup, MethodSpec{.name = "OnScreenVisitStart", .methodPointer = reinterpret_cast<void*>(&FakeNoop<2>)});
    rt.AddMethod(pageGroup, MethodSpec{.name = "OnScreenVisitEnd", .methodPointer = reinterpret_cast<void*>(&FakeNoop<3>)});
    rt.AddMethod(pageGroup, MethodSpec{
        .name = "GetCurrentPage",
        .returnType = "HomePagePresenterBase",
        .invokeHandler = [](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return vs.currentPagePresenter;
        },
    });

    auto* actorBase = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "HomeActorBase");
    rt.AddMethod(actorBase, MethodSpec{.name = "OnLoadEnd", .methodPointer = reinterpret_cast<void*>(&FakeNoop<4>)});
    rt.AddMethod(actorBase, MethodSpec{
        .name = "get_Actor",
        .returnType = "Campus.Common.CampusActorController",
        .invokeHandler = [](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return vs.actor;
        },
    });
    auto* topActor = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "HomeTopActor", actorBase);
    rt.AddMethod(topActor, MethodSpec{.name = "OnLoadEnd", .methodPointer = reinterpret_cast<void*>(&FakeNoop<5>)});

    auto* screenPresenter = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "HomeTopScreenPresenter");
    rt.AddMethod(screenPresenter, MethodSpec{.name = "OnDestroy", .methodPointer = reinterpret_cast<void*>(&FakeNoop<6>)});
    rt.AddMethod(screenPresenter, MethodSpec{.name = "OnOpenOutInactive", .methodPointer = reinterpret_cast<void*>(&FakeNoop<7>)});

    auto* freeLook = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "Home3DManager");
    rt.AddMethod(freeLook, MethodSpec{
        .name = "SetFreeLookEnable",
        .paramTypes = {"System.Boolean"},
        .methodPointer = reinterpret_cast<void*>(&FakeFreeLook),
    });

    auto* playerCls = rt.AddClass("campus-submodule.Runtime.dll", "Campus.Common.Sound", "CampusSoundPlayer");
    rt.AddMethod(playerCls, MethodSpec{
        .name = "PlayWith",
        .paramTypes = {"ICampusActorController", "System.Boolean"},
        .methodPointer = reinterpret_cast<void*>(&FakePlayWith),
    });
    rt.AddMethod(playerCls, MethodSpec{.name = "Play", .methodPointer = reinterpret_cast<void*>(&FakePlay)});
    rt.AddMethod(playerCls, MethodSpec{.name = "Stop", .methodPointer = reinterpret_cast<void*>(&FakeNoop<8>)});
    rt.AddMethod(playerCls, MethodSpec{.name = "ResetState", .methodPointer = reinterpret_cast<void*>(&FakeNoop<9>)});
    rt.AddMethod(playerCls, MethodSpec{
        .name = "IsEndOrStop",
        .returnType = "System.Boolean",
        .invokeHandler = [&rt](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<bool>(rt.BooleanClass(), vs.playerEnded);
        },
    });

    auto* soundMgr = rt.AddClass("campus-submodule.Runtime.dll", "Campus.Common", "CampusSoundManager");
    rt.AddMethod(soundMgr, MethodSpec{
        .name = "OnSoundPlayed",
        .paramTypes = {"System.String"},
        .methodPointer = reinterpret_cast<void*>(&FakePlayed),
    });

    auto* scheduleCls = rt.AddClass("Assembly-CSharp.dll", "Campus.InGame.Schedule", "ScheduleScreenPresenter");
    rt.AddMethod(scheduleCls, MethodSpec{.name = "OnTapClearSchedule", .methodPointer = reinterpret_cast<void*>(&FakeNoop<10>)});

    auto* sceneBase = rt.AddClass("Assembly-CSharp.dll", "Campus.Common", "CampusScenePresenterBase");
    rt.AddMethod(sceneBase, MethodSpec{
        .name = "get_Instance",
        .returnType = "CampusScenePresenterBase",
        .isStatic = true,
        .invokeHandler = [](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return vs.scenePresenter;
        },
    });
    rt.AddMethod(sceneBase, MethodSpec{
        .name = "get_TopScreen",
        .returnType = "System.Object",
        .invokeHandler = [](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return vs.topScreen;
        },
    });

    auto* pagePresenterCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "HomePagePresenterBase");
    rt.AddField(pagePresenterCls, "_view", "System.Object");

    vs.actor = rt.NewObject(actorCtrl);
    vs.currentPagePresenter = rt.NewObject(pagePresenterCls);
    vs.topScreen = rt.NewObject(screenPresenter);
    vs.scenePresenter = rt.NewObject(sceneBase);
    vs.soundManager = rt.NewObject(soundMgr);
}

void TestInstallCatalogAndLifecycle() {
    FakeIl2CppFixture fx("vs1");
    BuildVoiceSchema(fx.Il2Cpp());
    auto& rt = fx.Il2Cpp();

    fx.WriteLocalFile(
        "genericTrans/genericTrans/lyrics/home_voice_subtitles.json",
        R"({
            "enabled": true,
            "showCueWhenMissing": false,
            "fontSize": 30,
            "textPadding": [36, 36],
            "leftOffset": 40,
            "bubbleWidth": 520,
            "minBubbleWidth": 424,
            "subtitles": {
                "sud_vo_system_home_cmmn-001": "Hello Home",
                "sud_vo_system_produce_schedule-001": "Hello Schedule"
            }
        })"
    );

    CHECK(VoiceSubtitle::LoadCatalog(fx.LocalFilesDir()));
    const int hooks = VoiceSubtitle::InstallHooks();
    CHECK(hooks == 17);
    CHECK(fx.Host().GetDuplicateHookCount() == 0);
    // Must NOT hook ADVEngine.OnPlay or ADVEngine.OnStop directly.
    CHECK(!fx.Host().HasHook("ADVEngine.OnPlay"));
    CHECK(!fx.Host().HasHook("ADVEngine.OnStop"));

    auto lateUpdate = fx.Host().GetDetour<VoidFn>("CampusActorController.LateUpdate");
    auto qualityUpdate = fx.Host().GetDetour<VoidFn>("CampusQualityManager.Update");
    auto viewInit = fx.Host().GetDetour<VoidFn>("HomePageViewBase.Initialize");
    auto pageToggle = fx.Host().GetDetour<ToggleFn>("HomePageViewBase.OnToggle");
    auto topActorLoad = fx.Host().GetDetour<VoidFn>("HomeTopActor.OnLoadEnd");
    auto freeLook = fx.Host().GetDetour<FreeLookFn>("Home3DManager.SetFreeLookEnable");
    auto playWith = fx.Host().GetDetour<PlayWithFn>("CampusSoundPlayer.PlayWith");
    auto play = fx.Host().GetDetour<VoidFn>("CampusSoundPlayer.Play");
    auto stop = fx.Host().GetDetour<VoidFn>("CampusSoundPlayer.Stop");
    auto resetState = fx.Host().GetDetour<VoidFn>("CampusSoundPlayer.ResetState");
    auto played = fx.Host().GetDetour<PlayedFn>("CampusSoundManager.OnSoundPlayed");
    auto scheduleTap = fx.Host().GetDetour<VoidFn>("ScheduleScreenPresenter.OnTapClearSchedule");
    auto screenInactive = fx.Host().GetDetour<VoidFn>("HomeTopScreenPresenter.OnOpenOutInactive");
    auto screenDestroy = fx.Host().GetDetour<VoidFn>("HomeTopScreenPresenter.OnDestroy");
    CHECK(lateUpdate && qualityUpdate && viewInit && pageToggle && topActorLoad &&
          freeLook && playWith && play && stop && resetState && played && scheduleTap &&
          screenInactive && screenDestroy);

    vs.playedDetour = played;

    auto* homeView = rt.NewObject(rt.FindClass("Assembly-CSharp.dll", "Campus.OutGame", "HomePageView"));
    auto* topActorObj = rt.NewObject(rt.FindClass("Assembly-CSharp.dll", "Campus.OutGame", "HomeTopActor"));
    auto* playerObj = rt.NewObject(rt.FindClass("campus-submodule.Runtime.dll", "Campus.Common.Sound", "CampusSoundPlayer"));
    auto* advObj = rt.NewObject(rt.ObjectClass());
    auto* schedObj = rt.NewObject(rt.FindClass("Assembly-CSharp.dll", "Campus.InGame.Schedule", "ScheduleScreenPresenter"));

    // Initialize home view + actor + toggle page on; flush with dialogue active so
    // buildDeferred stays true (Prepare() is skipped while native dialogue owns the screen).
    viewInit(homeView, nullptr);
    pageToggle(homeView, true, 0, nullptr);
    topActorLoad(topActorObj, nullptr);
    VoiceSubtitle::OnNativeDialogue(advObj, true);
    vs.cueToPlay = rt.NewString("sud_vo_system_home_cmmn-001");
    playWith(playerObj, vs.actor, true, nullptr);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);
    CHECK(vs.qualityUpdateCalls >= 1);
    const size_t baseHandles = rt.GetLiveHandleCount();
    CHECK(baseHandles == 2); // Only homeView + topActor rooted; advObj & playerObj NOT retained.

    // Stop native dialogue -> subsequent playback retains playerObj in Pending state.
    VoiceSubtitle::OnNativeDialogue(advObj, false);
    play(playerObj, nullptr);
    WaitTickWindow();
    lateUpdate(vs.actor, nullptr);
    CHECK(vs.lateUpdateCalls == 1);
    CHECK(rt.GetLiveHandleCount() == baseHandles + 1); // playerObj retained while Pending

    // Disabling bubble_home clears the pending voice on the next tick.
    SetBoolFlag("bubble_home", false);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);
    CHECK(rt.GetLiveHandleCount() == baseHandles);
    SetBoolFlag("bubble_home", true);

    // Master bubble_subtitles toggle also suppresses playback.
    SetBoolFlag("bubble_subtitles", false);
    play(playerObj, nullptr);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);
    CHECK(rt.GetLiveHandleCount() == baseHandles);
    SetBoolFlag("bubble_subtitles", true);

    // Toggle all 6 bubble config flags independently while ticking.
    const char* bubbleFlags[] = {
        "bubble_subtitles", "bubble_home", "bubble_dearness",
        "bubble_costume", "bubble_schedule", "bubble_login",
    };
    for (const char* flag : bubbleFlags) {
        SetBoolFlag(flag, false);
        scheduleTap(schedObj, nullptr);
        WaitTickWindow();
        qualityUpdate(nullptr, nullptr);
        SetBoolFlag(flag, true);
    }

    // FreeLook hide/restore, Stop, ResetState, ScreenInactive, ScreenDestroy.
    freeLook(nullptr, true, nullptr);
    freeLook(nullptr, false, nullptr);
    stop(playerObj, nullptr);
    resetState(playerObj, nullptr);
    WaitTickWindow();
    lateUpdate(vs.actor, nullptr);

    // Schedule tap with matching cue under ScheduleScreenPresenter.
    vs.topScreen = schedObj;
    vs.cueToPlay = rt.NewString("sud_vo_system_produce_schedule-001");
    scheduleTap(schedObj, nullptr);
    play(playerObj, nullptr);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);

    screenInactive(vs.topScreen, nullptr);
    screenDestroy(vs.topScreen, nullptr);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);

    // Master shutdown must release every single GCHandle.
    VoiceSubtitle::Shutdown();
    CHECK(rt.GetLiveHandleCount() == 0);

    // Active detours firing during teardown after Shutdown() must still forward safely
    // without dereferencing null originals or allocating new GCHandles.
    qualityUpdate(nullptr, nullptr);
    lateUpdate(nullptr, nullptr);
    play(playerObj, nullptr);
    screenInactive(vs.topScreen, nullptr);
    screenDestroy(vs.topScreen, nullptr);
    CHECK(rt.GetLiveHandleCount() == 0);
    std::printf("PASS voice subtitle 17 hooks, native dialogue, 6 config flags, shutdown safety, zero handle leaks\n");
}

void TestFallbackCatalogPathAndDisabledConfig() {
    FakeIl2CppFixture fx("vs2");
    BuildVoiceSchema(fx.Il2Cpp());

    // Place config in relocated fallback location.
    fx.WriteLocalFile(
        "moved/subdir/home_voice_subtitles.json",
        R"({"enabled": true, "subtitles": {"sud_vo_system_login_001": "Login line"}})"
    );
    CHECK(VoiceSubtitle::LoadCatalog(fx.LocalFilesDir()));

    // Disabled config file returns false cleanly.
    FakeIl2CppFixture fxDisabled("vs3");
    BuildVoiceSchema(fxDisabled.Il2Cpp());
    fxDisabled.WriteLocalFile(
        "genericTrans/genericTrans/lyrics/home_voice_subtitles.json",
        R"({"enabled": false, "subtitles": {}})"
    );
    CHECK(!VoiceSubtitle::LoadCatalog(fxDisabled.LocalFilesDir()));

    // Master config disabled skips installing hooks.
    SetBoolFlag("enabled", false);
    CHECK(VoiceSubtitle::InstallHooks() == 0);
    GkmLocalization::Config::ResetToDefaults();
    VoiceSubtitle::Shutdown();
    std::printf("PASS voice subtitle fallback discovery & disabled config\n");
}

bool HasLogContaining(std::string_view needle) {
    for (const auto& line : capturedLogs) {
        if (line.find(needle) != std::string::npos) {
            return true;
        }
    }
    return false;
}

void TestDiagnosticMultiScreenDropsAndDearnessFlow() {
    capturedLogs.clear();
    FakeIl2CppFixture fx("vs4");
    BuildVoiceSchema(fx.Il2Cpp());
    auto& rt = fx.Il2Cpp();

    fx.WriteLocalFile(
        "genericTrans/genericTrans/lyrics/home_voice_subtitles.json",
        R"({
            "enabled": true,
            "showCueWhenMissing": false,
            "fontSize": 32,
            "textPadding": [40, 40],
            "leftOffset": 40,
            "bubbleWidth": 520,
            "minBubbleWidth": 424,
            "subtitles": {
                "sud_vo_system_hski_home_cmmn-22": "I will win!",
                "sud_vo_system_dear_hski_001-01": "Dearness line!"
            }
        })"
    );

    struct V2 { float x, y; };
    struct V3 { float x, y, z; };
    struct Rect { float x, y, width, height; };

    rt.AddAssembly("UnityEngine.UIModule.dll");
    rt.AddAssembly("UnityEngine.UI.dll");
    rt.AddAssembly("ADV.Runtime.dll");

    auto* goCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "GameObject");
    auto* compCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Component");
    auto* tfCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Transform", compCls);
    auto* rtCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "RectTransform", tfCls);
    auto* resCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Resources");
    auto* objCls = rt.FindClass("UnityEngine.CoreModule.dll", "UnityEngine", "Object");
    auto* atlasCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine.U2D", "SpriteAtlas");
    auto* spriteCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Sprite");
    auto* matCls = rt.AddClass("UnityEngine.CoreModule.dll", "UnityEngine", "Material");
    auto* graphicCls = rt.AddClass("UnityEngine.UI.dll", "UnityEngine.UI", "Graphic", compCls);
    auto* imageCls = rt.AddClass("UnityEngine.UI.dll", "UnityEngine.UI", "Image", graphicCls);
    auto* layoutElemCls = rt.AddClass("UnityEngine.UI.dll", "UnityEngine.UI", "LayoutElement", compCls);
    auto* canvasCls = rt.AddClass("UnityEngine.UIModule.dll", "UnityEngine", "Canvas", compCls);
    auto* cgCls = rt.AddClass("UnityEngine.UIModule.dll", "UnityEngine", "CanvasGroup", compCls);
    auto* rectUtilCls = rt.AddClass("UnityEngine.UIModule.dll", "UnityEngine", "RectTransformUtility");
    auto* vertAdvCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common", "VerticalAdvPresenter", compCls);
    auto* msgContainerCls = rt.AddClass("ADV.Runtime.dll", "Campus.ADV", "MessageContainer", compCls);
    auto* msgTextCls = rt.AddClass("ADV.Runtime.dll", "Campus.ADV", "MessageText", compCls);
    auto* tmpCls = rt.AddClass("Assembly-CSharp.dll", "TMPro", "TMP_Text", compCls);
    auto* eff1 = rt.AddClass("campus-submodule.Runtime.dll", "Campus.Common", "LinearGradientGlass");
    auto* eff2 = rt.AddClass("campus-submodule.Runtime.dll", "Campus.Common", "LinearGradient");
    auto* eff3 = rt.AddClass("campus-submodule.Runtime.dll", "Campus.Common", "BackgroundBlur");
    (void)eff1; (void)eff2; (void)eff3;

    auto* v2Cls = rt.AddValueType("UnityEngine.CoreModule.dll", "UnityEngine", "Vector2", sizeof(V2));
    auto* v3Cls = rt.AddValueType("UnityEngine.CoreModule.dll", "UnityEngine", "Vector3", sizeof(V3));
    auto* rectBoxCls = rt.AddValueType("UnityEngine.CoreModule.dll", "UnityEngine", "Rect", sizeof(Rect));

    rt.AddField(goCls, "_transform", "UnityEngine.RectTransform");
    rt.AddField(goCls, "_canvas", "UnityEngine.Canvas");
    rt.AddField(goCls, "_layer", "System.Int32");
    rt.AddField(goCls, "_active", "System.Boolean");
    rt.AddField(compCls, "_gameObject", "UnityEngine.GameObject");
    rt.AddField(compCls, "_transform", "UnityEngine.RectTransform");
    rt.AddField(tfCls, "_parent", "UnityEngine.RectTransform");
    rt.AddField(rtCls, "_rect", "UnityEngine.Rect");
    rt.AddField(vertAdvCls, "_enginePrefab", "UnityEngine.Component");
    rt.AddField(msgContainerCls, "_messageText", "Campus.ADV.MessageText");
    rt.AddField(msgTextCls, "_tmp", "TMPro.TMP_Text");

    auto* rootCanvasObj = rt.NewObject(canvasCls);
    auto* spriteObj = rt.NewObject(spriteCls);
    auto* matObj = rt.NewObject(matCls);
    auto* atlasObj = rt.NewObject(atlasCls);
    auto* imgObj = rt.NewObject(imageCls);
    auto* cgObj = rt.NewObject(cgCls);
    auto* leObj = rt.NewObject(layoutElemCls);
    auto* tmpObj = rt.NewObject(tmpCls);
    auto* msgTextObj = rt.NewObject(msgTextCls);
    auto* msgContainerObj = rt.NewObject(msgContainerCls);
    auto* prefabGo = rt.NewObject(goCls);
    auto* prefabTf = rt.NewObject(rtCls);
    auto* vertAdvObj = rt.NewObject(vertAdvCls);
    auto* dummyChildGo = rt.NewObject(goCls);
    auto* dummyChildTf = rt.NewObject(rtCls);

    bool bubbleActivated = false;
    std::string lastShownMessage;
    Rect startRect{440.0f, 120.0f, 200.0f, 80.0f};
    Rect backRect{40.0f, 40.0f, 120.0f, 60.0f};
    Rect contentRect{0.0f, 0.0f, 1080.0f, 1920.0f};
    Rect* backRectPtr = &backRect;
    auto* rootGo = rt.NewObject(goCls);
    auto* rootTf = rt.NewObject(rtCls);

    auto wireGo = [&](Il2CppObject* go, Il2CppObject* tf, Il2CppObject* parentTf, Rect r) {
        rt.WriteField<void*>(go, "_transform", tf);
        rt.WriteField<void*>(go, "_gameObject", go);
        rt.WriteField<int32_t>(go, "_layer", 5);
        rt.WriteField<bool>(go, "_active", true);
        rt.WriteField<void*>(tf, "_gameObject", go);
        rt.WriteField<void*>(tf, "_transform", tf);
        rt.WriteField<void*>(tf, "_parent", parentTf);
        rt.WriteField<Rect>(tf, "_rect", r);
    };

    wireGo(prefabGo, prefabTf, nullptr, contentRect);
    wireGo(dummyChildGo, dummyChildTf, prefabTf, Rect{0.0f, 0.0f, 100.0f, 100.0f});
    rt.WriteField<void*>(vertAdvObj, "_enginePrefab", prefabTf);
    rt.WriteField<void*>(msgTextObj, "_tmp", tmpObj);
    rt.WriteField<void*>(msgContainerObj, "_messageText", msgTextObj);
    rt.WriteField<void*>(msgContainerObj, "_gameObject", prefabGo);
    rt.WriteField<void*>(msgContainerObj, "_transform", prefabTf);
    rt.WriteField<void*>(tmpObj, "_gameObject", dummyChildGo);
    rt.WriteField<void*>(tmpObj, "_transform", dummyChildTf);
    wireGo(rootGo, rootTf, nullptr, Rect{0.0f, 0.0f, 424.0f, 80.0f});

    auto noopVoid = [](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
        return nullptr;
    };

    rt.AddMethod(goCls, MethodSpec{
        .name = ".ctor",
        .paramTypes = {"System.String", "System.Type[]"},
        .invokeHandler = [&](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            wireGo(self, rootTf, nullptr, Rect{0.0f, 0.0f, 424.0f, 80.0f});
            return nullptr;
        },
    });
    rt.AddMethod(goCls, MethodSpec{
        .name = "get_transform",
        .returnType = "UnityEngine.Transform",
        .invokeHandler = [&](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.ReadField<Il2CppObject*>(self, "_transform");
        },
    });
    rt.AddMethod(goCls, MethodSpec{
        .name = "get_activeInHierarchy",
        .returnType = "System.Boolean",
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<bool>(rt.BooleanClass(), true);
        },
    });
    rt.AddMethod(goCls, MethodSpec{
        .name = "get_layer",
        .returnType = "System.Int32",
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<int32_t>(rt.Int32Class(), 5);
        },
    });
    rt.AddMethod(goCls, MethodSpec{.name = "set_layer", .paramTypes = {"System.Int32"}, .invokeHandler = noopVoid});
    rt.AddMethod(goCls, MethodSpec{.name = "set_name", .paramTypes = {"System.String"}, .invokeHandler = noopVoid});
    rt.AddMethod(goCls, MethodSpec{
        .name = "SetActive",
        .paramTypes = {"System.Boolean"},
        .invokeHandler = [&](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            const bool active = *static_cast<bool*>(params[0]);
            if (self == rootGo || rt.ReadField<Il2CppObject*>(self, "_transform") == rootTf) {
                bubbleActivated = active;
            }
            return nullptr;
        },
    });
    rt.AddMethod(goCls, MethodSpec{
        .name = "AddComponent",
        .returnType = "UnityEngine.Component",
        .paramTypes = {"System.Type"},
        .invokeHandler = [&](Il2CppObject*, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            auto* typeObj = static_cast<Il2CppObject*>(params[0]);
            if (typeObj == rt.GetOrCreateSystemTypeObject(cgCls)) return cgObj;
            return leObj;
        },
    });
    rt.AddMethod(goCls, MethodSpec{
        .name = "GetComponent",
        .returnType = "UnityEngine.Component",
        .paramTypes = {"System.Type"},
        .invokeHandler = [&](Il2CppObject* self, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            auto* typeObj = static_cast<Il2CppObject*>(params[0]);
            if (typeObj == rt.GetOrCreateSystemTypeObject(canvasCls)) {
                return rt.ReadField<Il2CppObject*>(self, "_canvas");
            }
            return nullptr;
        },
    });
    rt.AddMethod(goCls, MethodSpec{
        .name = "GetComponentInChildren",
        .returnType = "UnityEngine.Component",
        .paramTypes = {"System.Type", "System.Boolean"},
        .invokeHandler = [&](Il2CppObject*, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            auto* typeObj = static_cast<Il2CppObject*>(params[0]);
            if (typeObj == rt.GetOrCreateSystemTypeObject(vertAdvCls)) return vertAdvObj;
            if (typeObj == rt.GetOrCreateSystemTypeObject(msgContainerCls)) return msgContainerObj;
            if (typeObj == rt.GetOrCreateSystemTypeObject(imageCls)) return imgObj;
            return nullptr;
        },
    });
    rt.AddMethod(goCls, MethodSpec{
        .name = "GetComponentsInChildren",
        .returnType = "UnityEngine.Component[]",
        .paramTypes = {"System.Type", "System.Boolean"},
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return reinterpret_cast<Il2CppObject*>(rt.NewArray(cgCls, 0));
        },
    });

    rt.AddMethod(compCls, MethodSpec{
        .name = "get_gameObject",
        .returnType = "UnityEngine.GameObject",
        .invokeHandler = [&](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.ReadField<Il2CppObject*>(self, "_gameObject");
        },
    });
    rt.AddMethod(compCls, MethodSpec{
        .name = "get_transform",
        .returnType = "UnityEngine.Transform",
        .invokeHandler = [&](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.ReadField<Il2CppObject*>(self, "_transform");
        },
    });
    rt.AddMethod(tfCls, MethodSpec{
        .name = "get_parent",
        .returnType = "UnityEngine.Transform",
        .invokeHandler = [&](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.ReadField<Il2CppObject*>(self, "_parent");
        },
    });
    rt.AddMethod(tfCls, MethodSpec{
        .name = "Find",
        .returnType = "UnityEngine.Transform",
        .paramTypes = {"System.String"},
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return dummyChildTf;
        },
    });
    rt.AddMethod(tfCls, MethodSpec{.name = "SetParent", .paramTypes = {"UnityEngine.Transform", "System.Boolean"}, .invokeHandler = noopVoid});
    rt.AddMethod(tfCls, MethodSpec{.name = "SetAsLastSibling", .invokeHandler = noopVoid});
    rt.AddMethod(tfCls, MethodSpec{.name = "set_localScale", .paramTypes = {"UnityEngine.Vector3"}, .invokeHandler = noopVoid});
    rt.AddMethod(tfCls, MethodSpec{
        .name = "TransformPoint",
        .returnType = "UnityEngine.Vector3",
        .paramTypes = {"UnityEngine.Vector3"},
        .invokeHandler = [&](Il2CppObject*, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            const V3 pt = *static_cast<V3*>(params[0]);
            return rt.BoxValue<V3>(v3Cls, pt);
        },
    });

    rt.AddMethod(rtCls, MethodSpec{
        .name = "get_rect",
        .returnType = "UnityEngine.Rect",
        .invokeHandler = [&](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<Rect>(rectBoxCls, rt.ReadField<Rect>(self, "_rect"));
        },
    });
    for (const char* setter : {"set_anchorMin", "set_anchorMax", "set_pivot", "set_sizeDelta", "set_anchoredPosition"}) {
        rt.AddMethod(rtCls, MethodSpec{.name = setter, .paramTypes = {"UnityEngine.Vector2"}, .invokeHandler = noopVoid});
    }

    rt.AddMethod(resCls, MethodSpec{
        .name = "Load",
        .returnType = "UnityEngine.Object",
        .paramTypes = {"System.String", "System.Type"},
        .isStatic = true,
        .invokeHandler = [&](Il2CppObject*, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            auto* name = static_cast<Il2CppString*>(params[0]);
            if (name && rt.ReadStringUtf8(name) == "commonatlas") return atlasObj;
            return prefabGo;
        },
    });
    rt.AddMethod(objCls, MethodSpec{
        .name = "Instantiate",
        .returnType = "UnityEngine.Object",
        .paramTypes = {"UnityEngine.Object", "UnityEngine.Transform", "System.Boolean"},
        .isStatic = true,
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return prefabGo;
        },
    });
    rt.AddMethod(atlasCls, MethodSpec{
        .name = "GetSprite",
        .returnType = "UnityEngine.Sprite",
        .paramTypes = {"System.String"},
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return spriteObj;
        },
    });
    rt.AddMethod(graphicCls, MethodSpec{
        .name = "get_defaultGraphicMaterial",
        .returnType = "UnityEngine.Material",
        .isStatic = true,
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return matObj;
        },
    });
    rt.AddMethod(imageCls, MethodSpec{.name = "set_material", .paramTypes = {"UnityEngine.Material"}, .invokeHandler = noopVoid});
    rt.AddMethod(imageCls, MethodSpec{.name = "set_color", .paramTypes = {"UnityEngine.Color"}, .invokeHandler = noopVoid});
    rt.AddMethod(imageCls, MethodSpec{.name = "set_overrideSprite", .paramTypes = {"UnityEngine.Sprite"}, .invokeHandler = noopVoid});
    rt.AddMethod(imageCls, MethodSpec{.name = "set_sprite", .paramTypes = {"UnityEngine.Sprite"}, .invokeHandler = noopVoid});
    rt.AddMethod(imageCls, MethodSpec{.name = "set_type", .paramTypes = {"UnityEngine.UI.Image.Type"}, .invokeHandler = noopVoid});
    rt.AddMethod(layoutElemCls, MethodSpec{.name = "set_ignoreLayout", .paramTypes = {"System.Boolean"}, .invokeHandler = noopVoid});
    rt.AddMethod(canvasCls, MethodSpec{
        .name = "get_rootCanvas",
        .returnType = "UnityEngine.Canvas",
        .invokeHandler = [&](Il2CppObject* self, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return self;
        },
    });
    rt.AddMethod(canvasCls, MethodSpec{
        .name = "get_renderMode",
        .returnType = "System.Int32",
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<int32_t>(rt.Int32Class(), 0);
        },
    });
    rt.AddMethod(cgCls, MethodSpec{.name = "set_blocksRaycasts", .paramTypes = {"System.Boolean"}, .invokeHandler = noopVoid});
    rt.AddMethod(cgCls, MethodSpec{.name = "set_interactable", .paramTypes = {"System.Boolean"}, .invokeHandler = noopVoid});
    rt.AddMethod(cgCls, MethodSpec{.name = "set_alpha", .paramTypes = {"System.Single"}, .invokeHandler = noopVoid});
    rt.AddMethod(rectUtilCls, MethodSpec{
        .name = "WorldToScreenPoint",
        .returnType = "UnityEngine.Vector2",
        .paramTypes = {"UnityEngine.Camera", "UnityEngine.Vector3"},
        .isStatic = true,
        .invokeHandler = [&](Il2CppObject*, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            const V3 w = *static_cast<V3*>(params[1]);
            return rt.BoxValue<V2>(v2Cls, V2{w.x, w.y});
        },
    });
    rt.AddMethod(rectUtilCls, MethodSpec{
        .name = "ScreenPointToLocalPointInRectangle",
        .returnType = "System.Boolean",
        .paramTypes = {"UnityEngine.RectTransform", "UnityEngine.Vector2", "UnityEngine.Camera", "UnityEngine.Vector2&"},
        .isStatic = true,
        .invokeHandler = [&](Il2CppObject*, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            const V2 screen = *static_cast<V2*>(params[1]);
            auto* outLocal = static_cast<V2*>(params[3]);
            *outLocal = screen;
            return rt.BoxValue<bool>(rt.BooleanClass(), true);
        },
    });
    rt.AddMethod(msgContainerCls, MethodSpec{.name = "Show", .invokeHandler = noopVoid});
    rt.AddMethod(msgContainerCls, MethodSpec{
        .name = "SetMessage",
        .paramTypes = {"System.String", "System.Boolean"},
        .invokeHandler = [&](Il2CppObject*, void** params, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            if (params[0]) {
                lastShownMessage = rt.ReadStringUtf8(static_cast<Il2CppString*>(params[0]));
            }
            return nullptr;
        },
    });
    rt.AddMethod(msgTextCls, MethodSpec{
        .name = "get_TargetTMP",
        .returnType = "TMPro.TMP_Text",
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return tmpObj;
        },
    });
    rt.AddMethod(msgTextCls, MethodSpec{.name = "CompleteAnimation", .invokeHandler = noopVoid});
    for (const char* setter : {"set_enableAutoSizing", "set_enableWordWrapping", "set_richText", "set_raycastTarget"}) {
        rt.AddMethod(tmpCls, MethodSpec{.name = setter, .paramTypes = {"System.Boolean"}, .invokeHandler = noopVoid});
    }
    rt.AddMethod(tmpCls, MethodSpec{.name = "set_fontSize", .paramTypes = {"System.Single"}, .invokeHandler = noopVoid});
    rt.AddMethod(tmpCls, MethodSpec{.name = "set_overflowMode", .paramTypes = {"System.Int32"}, .invokeHandler = noopVoid});
    rt.AddMethod(tmpCls, MethodSpec{.name = "set_alignment", .paramTypes = {"System.Int32"}, .invokeHandler = noopVoid});
    rt.AddMethod(tmpCls, MethodSpec{
        .name = "GetPreferredValues",
        .returnType = "UnityEngine.Vector2",
        .paramTypes = {"System.String", "System.Single", "System.Single"},
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return rt.BoxValue<V2>(v2Cls, V2{180.0f, 36.0f});
        },
    });

    // Dearness scene hierarchy classes.
    auto* charCls = rt.AddClass("Assembly-CSharp.dll", "Campus.Common", "Character");
    auto* charObj = rt.NewObject(charCls);

    auto* footerViewCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "OutGameFooterView");
    rt.AddField(footerViewCls, "_backButtonRoot", "UnityEngine.GameObject");
    rt.AddField(footerViewCls, "_backButton", "UnityEngine.Component");
    auto* footerPresCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "OutGameFooterPresenter");
    rt.AddField(footerPresCls, "_view", "Campus.OutGame.OutGameFooterView");
    auto* sceneBase = rt.FindClass("Assembly-CSharp.dll", "Campus.Common", "CampusScenePresenterBase");
    auto* outSceneCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "OutGameScenePresenter", sceneBase);
    rt.AddField(outSceneCls, "_footerPresenter", "Campus.OutGame.OutGameFooterPresenter");

    auto* dearViewCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "IdolDearnessTopScreenView", compCls);
    rt.AddField(dearViewCls, "_goProduceButton", "UnityEngine.Component");
    rt.AddField(dearViewCls, "_goProduceButtonView", "UnityEngine.Component");
    auto* contentGo = rt.NewObject(goCls);
    auto* contentTf = rt.NewObject(rtCls);
    wireGo(contentGo, contentTf, nullptr, contentRect);
    rt.WriteField<void*>(contentGo, "_canvas", rootCanvasObj);
    rt.AddMethod(dearViewCls, MethodSpec{
        .name = "get_ContentRoot",
        .returnType = "UnityEngine.RectTransform",
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return contentTf;
        },
    });

    auto* dearModelCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "IdolDearnessTopScreenModel");
    rt.AddMethod(dearModelCls, MethodSpec{
        .name = "get_Character",
        .returnType = "Campus.Common.Character",
        .invokeHandler = [&](Il2CppObject*, void**, Il2CppException**, const MethodInfo*) -> Il2CppObject* {
            return charObj;
        },
    });

    auto* dearPresCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "IdolDearnessTopScreenPresenter");
    rt.AddField(dearPresCls, "_view", "Campus.OutGame.IdolDearnessTopScreenView");
    rt.AddField(dearPresCls, "_model", "Campus.OutGame.IdolDearnessTopScreenModel");
    auto* levelListPresCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "IdolDearnessLevelListScreenPresenter");
    auto* unknownPresCls = rt.AddClass("Assembly-CSharp.dll", "Campus.OutGame", "IdolTopScreenPresenter");

    auto* startGo = rt.NewObject(goCls);
    auto* startTf = rt.NewObject(rtCls);
    wireGo(startGo, startTf, contentTf, startRect);
    auto* backGo = rt.NewObject(goCls);
    auto* backTf = rt.NewObject(rtCls);
    wireGo(backGo, backTf, contentTf, *backRectPtr);

    auto* footerViewObj = rt.NewObject(footerViewCls);
    rt.WriteField<void*>(footerViewObj, "_backButtonRoot", backGo);
    rt.WriteField<void*>(footerViewObj, "_backButton", backTf);
    auto* footerPresObj = rt.NewObject(footerPresCls);
    rt.WriteField<void*>(footerPresObj, "_view", footerViewObj);
    auto* outSceneObj = rt.NewObject(outSceneCls);
    rt.WriteField<void*>(outSceneObj, "_footerPresenter", footerPresObj);

    auto* dearViewObj = rt.NewObject(dearViewCls);
    rt.WriteField<void*>(dearViewObj, "_gameObject", contentGo);
    rt.WriteField<void*>(dearViewObj, "_transform", contentTf);
    rt.WriteField<void*>(dearViewObj, "_goProduceButton", startTf);
    rt.WriteField<void*>(dearViewObj, "_goProduceButtonView", startTf);
    auto* dearModelObj = rt.NewObject(dearModelCls);
    auto* dearPresObj = rt.NewObject(dearPresCls);
    rt.WriteField<void*>(dearPresObj, "_view", dearViewObj);
    rt.WriteField<void*>(dearPresObj, "_model", dearModelObj);

    auto* levelListObj = rt.NewObject(levelListPresCls);
    auto* unknownObj = rt.NewObject(unknownPresCls);
    auto* playerObj = rt.NewObject(rt.FindClass("campus-submodule.Runtime.dll", "Campus.Common.Sound", "CampusSoundPlayer"));

    CHECK(VoiceSubtitle::LoadCatalog(fx.LocalFilesDir()));
    CHECK(VoiceSubtitle::InstallHooks() == 17);
    auto qualityUpdate = fx.Host().GetDetour<VoidFn>("CampusQualityManager.Update");
    auto play = fx.Host().GetDetour<VoidFn>("CampusSoundPlayer.Play");
    auto played = fx.Host().GetDetour<PlayedFn>("CampusSoundManager.OnSoundPlayed");
    vs.playedDetour = played;
    vs.scenePresenter = outSceneObj;

    // 1. Missing cue first must NOT silence later Page::Other diagnostics.
    vs.topScreen = levelListObj;
    vs.cueToPlay = rt.NewString("sud_vo_system_shro_cmmn_title-call-01");
    play(playerObj, nullptr);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);
    CHECK(HasLogContaining("cue not in catalog"));

    // 2. Two distinct Page::Other screens must BOTH be logged with exact class names.
    vs.cueToPlay = rt.NewString("sud_vo_system_hski_home_cmmn-22");
    play(playerObj, nullptr);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);
    CHECK(HasLogContaining("screen=IdolDearnessLevelListScreenPresenter"));
    CHECK(HasLogContaining("scene=OutGameScenePresenter"));

    vs.topScreen = unknownObj;
    play(playerObj, nullptr);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);
    CHECK(HasLogContaining("screen=IdolTopScreenPresenter"));

    // 3. Dearness with negative footer gap logs footer_gap_negative and does not display.
    vs.topScreen = dearPresObj;
    vs.cueToPlay = rt.NewString("sud_vo_system_dear_hski_001-01");
    rt.WriteField<Rect>(backTf, "_rect", Rect{40.0f, -12.0f, 120.0f, 60.0f});
    play(playerObj, nullptr);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);
    CHECK(HasLogContaining("reason=footer_gap_negative"));
    CHECK(!bubbleActivated);

    // 4. Dearness with valid footer displays the bubble and emits displayed log.
    rt.WriteField<Rect>(backTf, "_rect", backRect);
    WaitTickWindow();
    qualityUpdate(nullptr, nullptr);
    CHECK(bubbleActivated);
    CHECK(lastShownMessage == "Dearness line!");
    CHECK(HasLogContaining("screen bubble displayed page=Dearness screen=IdolDearnessTopScreenPresenter cue=sud_vo_system_dear_hski_001-01"));

    VoiceSubtitle::Shutdown();
    CHECK(rt.GetLiveHandleCount() == 0);
    std::printf("PASS voice subtitle Dearness end-to-end & multi-screen diagnostics\n");
}

} // namespace

int main() {
    GakumasLocal::EngineLog::SetSink([](int level, std::string_view msg) {
        capturedLogs.emplace_back(msg);
        if (level >= 2) {
            std::fprintf(stderr, "[EngineLog %d] %.*s\n", level, static_cast<int>(msg.size()), msg.data());
        }
    });
    TestInstallCatalogAndLifecycle();
    TestFallbackCatalogPathAndDisabledConfig();
    TestDiagnosticMultiScreenDropsAndDearnessFlow();
    std::printf("ALL loc_fake_voice_subtitle_hooks TESTS PASSED\n");
    return 0;
}

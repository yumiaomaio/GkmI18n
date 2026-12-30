# Upstream Provenance & Sync Policy

## Pinned Baselines

| Component | Repository | Version / Tag | Commit / Reference | License |
| --- | --- | --- | --- | --- |
| Localization engine & hooks | `gkms-localify-dmm` | `v3.6.6` | `56957a62b6093de08377a9fb5f5fa5f339b16bd9` (`56957a6`) | GPLv3 |
| Translation data | `GakumasTranslationData` | `v2.3.81` | `v2.3.81` | Upstream data repo |

## Two-Zone Repository Layout

This package is split into two strictly separated source zones so future upstream rebases remain mechanical and auditable:

1. **`src/shell/` — Original Windows C++23 Plugin Shell**
   - Clean-room Windows C++23 implementation following `CODE_STYLE_GUIDE.md`.
   - Owns the C ABI boundary (`include/gkmlocalization/abi.h`), single exported entry point (`GkmLocalizationGetApi`), host bridge (logging, hook registration, notify/toast/confirm dialogs), lock-free settings bitmask and atomic JSON persistence, injectable `Il2CppApi` table, WinHTTP + streaming `miniz` updater, and `MirrorEntry` lifecycle dispatch.
   - Contains **no** copied upstream code and zero dependency on `src/mirror/` except via `src/shell/mirror_hooks_entry.hpp`.

2. **`src/mirror/` — Upstream-Faithful Mirror (`gkms-localify-dmm` v3.6.6)**
   - `src/mirror/engine/` compiles standalone into `gkms_localization_mirror_engine` (zero dependency on `src/shell/` or Unity/IL2CPP).
   - `src/mirror/hooks/` adapts upstream hook logic to `GkmLocalization::Il2Cpp`, `HookBridge`, `Config`, and host-forwarded `onAdvPlay` / `onAdvStop`.
   - Preserves upstream module boundaries, function/class names, branch ordering, and upstream quirks (such as `generic.split.json` clearing prior splits and `genericTrans/**/*.split.json` loading into both `genericSplitText` and `genericText`) so future diffs against upstream remain clean.
   - **Local Patch Rule:** Every intentional deviation from upstream inside `src/mirror/` is annotated inline with `// LOCAL PATCH: <reason>` and listed in the table below.

## Area Mapping (`upstream-v366` -> `gkms-localization`)

### A1. Text Dictionary, Formatting, i18n & ADV Resources
| Upstream File / Symbols (`src/GakumasLocalify/`) | Mirror File / Symbols | Notes |
| --- | --- | --- |
| `string_parser/StringParser.{hpp,cpp}` (`ParseItems::{parse, ToFmtString, GetFlagValues, MergeText, GetFlagCount}`), `Misc.cpp` (`ToUTF16`, `ToUTF8`, `stringFormatString`, `split`, `split_once`) | `src/mirror/engine/string_parser.{hpp,cpp}` | Exact `{n}` / 0..24-arg behavior preserved (`std::vformat` + Windows UTF conversion). |
| `Local.{h,cpp}` (`IsTranslated`, `LoadData`, `GetI18n`, `GetGenericText`, `ProcessGenericTextLabels`, `IsPureStringValue`, `SplitByTags`, `ReplaceNumberComma`, `GetSplitTagsTranslationFull`, `GetResourceText`) | `src/mirror/engine/local.{hpp,cpp}` (`Local::TextDictionary`, `Local::ResourceIndex`, free helpers) | Exact load order; skips `home_voice_subtitles.json` and `pCardTypes.json`; preserves `*.split.json` double-load quirk. |
| `Hook.cpp` (`I18nHelper_SetValue`, `TMP_Text_set_text`, `TMP_Text_SetText_{1,2}`, `TMP_Text_PopulateTextBackingArray`, `TMP_Text_SetCharArray`, `TextMeshProUGUI_Awake`, `UIText_set_text`, `TextField_set_value`, `OctoResourceLoader_LoadFromCacheOrDownload`) | `src/mirror/hooks/text_hooks.{hpp,cpp}` | `Octo.OnDownloadProgress.Invoke` skipped (ICF x62). `UI_I18n_GetOrDefault` remains disabled. |

### A2. Master Table Localization
| Upstream File / Symbols (`src/GakumasLocalify/`) | Mirror File / Symbols | Notes |
| --- | --- | --- |
| `MappedInput.hpp` (`MappedInput`) | `src/mirror/engine/mapped_input.hpp` | Windows-only `CreateFileW` + `CreateFileMappingW` + `ifstream` fallback. |
| `MasterLocal.{h,cpp}` (`JsonValueType`, `ItemRule`, `TableLocalData`, `TranslationTables`, `LoadTable`, `LoadData`, `IsTranslated`, `GetTransString`, `GetTransArrayString`) | `src/mirror/engine/master_local_rules.{hpp,cpp}` (`MasterLocal::Dictionary`, `LoadTable`, `Table`/`Snapshot` aliases) | Preserves 256-row streaming batch parser, full-doc fallback, and `BuildObjectItemLocalRule` first-row-stop rule. |
| `MasterLocal.cpp` (`FieldController`, `LocalizeMasterItem`, `RegisterDescriptionList`), `Hook.cpp` (`MessageExtensions_MergeFrom`) | `src/mirror/hooks/master_hooks.{hpp,cpp}` | Feeds `DescriptionOrigins::Register` for v3.6.5 description ordering. |

### A3. v3.6.5 Description Ordering & Skill List Height
| Upstream File / Symbols (`src/GakumasLocalify/`) | Mirror File / Symbols | Notes |
| --- | --- | --- |
| `DescriptionOrder.hpp` (`Kind`, `Source`, `Segment`, `Piece`, `Rule`, `Plan`, `Valid`, `Project`) | `src/mirror/engine/description_order.hpp` | Pure model; zero Unity dependencies. |
| `DescriptionPhrases.hpp` (`Phrases::{ParseSource, Same, Matches, Load, Reorder}`) | `src/mirror/engine/description_phrases.{hpp,cpp}` | Template `Load` in header; matching/reordering in `.cpp`. |
| `DescriptionOrigins.hpp` (`Enabled`, `Configure`, `Wants`, `Register`, `Inherit`, `Resolve`) | `src/mirror/engine/description_origins.{hpp,cpp}` (`Registry`, `RuntimeOps`, `DefaultRegistry`) | Decoupled from UnityResolve/IL2CPP via `RuntimeOps` weak-ref callbacks. |
| `DescriptionDmm.hpp` (`Prepare`, `Display`, `Measure`, `References`, `CopySegment`, `CloneSegment`, `Flatten`, `ChoiceSelected`, `GetSuggestion`, `CardSelected`, `SkillList<0..1>`, `MeasureSkill<0..2>`, trace probes) | `src/mirror/hooks/description_hooks.{hpp,cpp}` (`Description::{LoadConfig, InstallHooks, Reset}`) | 3 core + 11 optional source/skill hooks + 3 trace-only probes; reads `local-files/descriptionOrder.json`. |

### A4. Font Replacement & TMP Glyph Atlas Batching
| Upstream File / Symbols (`src/GakumasLocalify/`) | Mirror File / Symbols | Notes |
| --- | --- | --- |
| `Hook.cpp` (`LoadExtraAssetBundle`, `GetReplaceFont`, `UpdateFont`, `AtlasBatch::{Resolve, Flush}`, `TMP_UpdateManager_DoRebuilds`, `TMP_FontAsset_TryAddCharacterInternal`), `windowsPlatform.cpp` (`LoadAssetBundle`) | `src/mirror/hooks/font_hooks.{hpp,cpp}` | Loads `assets/fonts/gkamszhfontmix.otf` from `local-files/gakumasassets`; skips `campusalphanumeric`; 4096x4096 multi-atlas dynamic setup. |

### A5. Chinese Text Spacing
| Upstream File / Symbols (`src/GakumasLocalify/`) | Mirror File / Symbols | Notes |
| --- | --- | --- |
| `TextSpacing.hpp` (`Element`, `IsChinese`, `Role`, `StoryLabels`, `Resolve`, `ScopedSpacing`) | `src/mirror/engine/text_spacing.hpp` | Pure header; horizontal ADV body=6, ruby/speaker=12, outlined CJK=8, non-outlined=0. |
| `Hook.cpp` (`ADVEngine_OnPlay`, `ADVEngine_OnStop`, `HasVisibleOutline`, `LayoutSpacing`, `TMP_CalculatePreferredValues`, `TextMeshProUGUI_GenerateTextMesh`, `TextMeshPro_GenerateTextMesh`) | `src/mirror/hooks/spacing_hooks.{hpp,cpp}` | `OnAdvPlay`/`OnAdvStop` forwarded from host GkmCore (no duplicate `ADVEngine` hook). |

### A6. Five-Scene Voice Subtitle Bubbles
| Upstream File / Symbols (`src/GakumasLocalify/`) | Mirror File / Symbols | Notes |
| --- | --- | --- |
| `VoiceSubtitle.hpp` (`IsVoice`, `Catalog::{Load, Lookup}`, `PlayContext`, `PlayScope`, `Scene`, `Playback<PlayerRef>`) | `src/mirror/engine/voice_subtitle.{hpp,cpp}` | Zero-alloc `Lookup(std::string_view)` via `TextMap`. |
| `VoiceBubbleLayout.hpp` (`Page`, `Enabled`, `Identify`, `Matches`, `ScheduleTap`, `Rect`, `Anchor`, `CenteredAbove`, `Dearness`, `Costume`, `CostumePlacement`, `Schedule`, `Login`, `Viewport`) | `src/mirror/engine/voice_bubble_layout.hpp` | Decoupled from `Config::bubble*` via `BubbleConfig` struct / `EnabledFn`. |
| `config/BubbleSettings.hpp` (6 toggles) | `src/shell/config.{hpp,cpp}` | Packed into lock-free `std::atomic<uint32_t>` bitmask. |
| `HomeVoiceSubtitle.hpp` + `HomeVoiceBubblePng.hpp` + `VoiceScreens.inl` (17 screen/tick/audio hooks) | `src/mirror/hooks/voice_subtitle_hooks.{hpp,cpp}` (`VoiceSubtitle::{LoadCatalog, InstallHooks, OnNativeDialogue, Shutdown}`) | Reads `home_voice_subtitles.json` (primary + fallback search); embedded PNG glass bubble with native blur and semi-transparent fallback (`CheckGlass`); no direct `ADVEngine` hooks. |

### A7. Texture Replacement (Unity 6 Active Path)
| Upstream File / Symbols (`src/GakumasLocalify/`) | Mirror File / Symbols | Notes |
| --- | --- | --- |
| `HookTexture.cpp` + `Hook.cpp` (`CanvasRenderer_SetTexture`) | `src/mirror/hooks/texture_hooks.{hpp,cpp}` | Active Unity 6 path only (`CanvasRenderer.SetTexture`); checks `<rootDir>/texture2d` then `<localFilesDir>/texture2d`; routes `img_general_comic_` / `img_general_comic4_` to `image/comic/{1ko,4ko}` when `enable_comic_textures` is on; revision-based cache refresh runs on the game thread. |

### A8. Data Layout, Lifecycle & Updater Contract
| Upstream Area | Mirror / Shell File | Notes |
| --- | --- | --- |
| `Plugin.cpp` / `Hook.cpp` install & reload glue | `src/mirror/hooks/mirror_state.{hpp,cpp}`, `src/mirror/hooks/mirror_entry.cpp` | Registers `MirrorEntry::AutoRegister`; wires `EngineLog::SetSink` and `ExternalTranslatedPredicate` prior to hook install; loads data on managed worker thread. |
| `resourceUpdate/{resourceUpdate.cpp,ResourceSource.hpp,TexturePacks.hpp}` | `src/shell/data/{version,http,zip_archive,updater}.{hpp,cpp}` | Clean-room rewrite: WinHTTP `Content-Length` check, streaming `miniz` extraction with traversal/quota guards, staging + backup + rollback, mutually exclusive `onConfirm`/`onDismiss`; split base (`texture2d.zip`) and comic (`texture2d-comic.zip`) feeds with legacy URL migration and base-update comic preservation. |
| `utils/{text_spacing,voice_subtitle,description_order,description_adapter}_test.cpp` | `tests/differential/*` (L1) & `tests/fake_il2cpp/*` (L2) | Pure parity, direct unmodified upstream differential checks, real-data checks, and offline Fake-IL2CPP hook tests. |

## Intentional Deviations (`// LOCAL PATCH:`)

| File | Symbol / Area | Reason |
| --- | --- | --- |
| `src/mirror/engine/engine_log.hpp` | `EngineLog::SetSink` | Decouples mirror engines and tests from `src/shell/runtime.cpp` via atomic callback sink. |
| `src/mirror/engine/string_hash.hpp` | `TransparentStringHash`, `TextMap`, `TextSet` | Enables zero-allocation `std::string_view` lookups across dictionary, master pool, and voice catalog. |
| `src/mirror/engine/mapped_input.hpp` | `MappedInput` | Windows-only implementation (removes POSIX `mmap` branch). |
| `src/mirror/engine/string_parser.{hpp,cpp}` | `ToUTF16`/`ToUTF8`, `stringFormatString` | Replaces `cpprest`/`std::codecvt` and `fmt::format` with Windows UTF APIs and C++23 `std::vformat`. |
| `src/mirror/engine/local.{hpp,cpp}` | `TextDictionary`, `ResourceIndex` | Atomic `std::shared_ptr<const Snapshot>`, `ends_with('+')` precheck, skips unused `unTransResultRet` vector when not dumping, lock-free `ExternalTranslatedFn`, one-shot resource index with leading `/`/`\\`, `:`, and `..` rejection. |
| `src/mirror/engine/master_local_rules.{hpp,cpp}` | `TableLocalData::Publish`, `IsTranslated` | Transparent lookup during `Publish` and zero-allocation `IsTranslated(std::string_view)`. |
| `src/mirror/engine/description_origins.{hpp,cpp}` | `RuntimeOps`, `Registry` | Decouples weak-handle provenance tracking from UnityResolve/IL2CPP for offline testing and injectable runtime. |
| `src/mirror/engine/voice_subtitle.{hpp,cpp}` | `Catalog::lines`, `Lookup` | Uses `TextMap<std::string>` for zero-allocation `Lookup(std::string_view)`. |
| `src/mirror/engine/voice_bubble_layout.hpp` | `BubbleConfig`, `EnabledFn` | Decouples page enable checks from global `Config::bubble*` atomics. |
| `src/mirror/hooks/text_hooks.cpp` | `inTextHook`, `SetText`, `SetCharArray`, `Awake`, `Octo` | Re-entrancy guard, ICF-aware `TMP_Text.SetText` dedup (installs 2-arg once if folded), cached `set_text` / `get_text` `MethodInfo*`, `ResourceIndex` + `IsSafeResourceRequest`, lock-free `Config` bitmask. |
| `src/mirror/hooks/master_hooks.cpp` | `MergeFrom`, `FieldController`, `ListView` | Wildcard `"*"` for `ReadOnlySpan<byte>`, transparent value-keyed accessor cache, per-class `ListView` cache, reusable `thread_local` key buffers. |
| `src/mirror/hooks/font_hooks.cpp` | `IsNativeObjectAlive`, `AtlasBatch`, `UpdateFont` | `CallStatic<bool>` for `IsNativeObjectAlive`, POD `__try/__finally` guards around `AtlasBatch` and `SetTextureUploadMode(false->true)`, corrupt/missing bundle backoff, per-asset `reportedAtlasPages` under mutex. |
| `src/mirror/hooks/spacing_hooks.cpp` | `OnAdvPlay`, `OnAdvStop` | Driven by host GkmCore `api->onAdvPlay`/`onAdvStop` instead of hooking `ADVEngine.OnPlay`/`OnStop` directly. |
| `src/mirror/hooks/texture_hooks.cpp` | `scannedRoots`, `missedTextureNames` | `CallStatic<bool>` for `IsNativeObjectAlive`, separate `scannedRoots` set so empty dirs are scanned once, negative-lookup cache cleared on reload. |
| `src/mirror/hooks/description_hooks.cpp` | `Il2Cpp::GetApi()`, `GcRef`, exception guards | Uses injectable Unity 6 `uintptr_t` handles, `std::format` logging, `Config` toggles, and `try/catch` guards on every detour; preserves ICF x297 class-identity guard on `ProduceSkill.get_DescriptionList`. |
| `src/mirror/hooks/voice_subtitle_hooks.cpp` | `OnNativeDialogue`, `GcRef`, `MetadataCache` | Uses injectable Unity 6 `uintptr_t` handles, `Config` lock-free bitmask, clearable metadata cache, primary+fallback catalog search, exception guards, and host-forwarded `OnNativeDialogue`. |
| `src/mirror/hooks/voice_subtitle_hooks.cpp` | `MakeBubbleSprite`, `LoadBubbleTexture`, `SelectBubbleSprites`, `GlassFallback`, `Bubble::CheckGlass`, `RoundedBackground` | Ports v3.6.6 bubble glass (`home_voice_bubble_png.hpp`); writes `_alphaSoftness` through the injectable `field_set_value` binding with offset fallback. |
| `src/mirror/engine/local.cpp` | `pCardTypes.json` skip in VFS loader | Upstream only has the loose-file loader; the plugin's `local-files.zip` VFS path skips the same dedicated files. |
| `src/shell/il2cpp/api.{hpp,cpp}`, `tests/fake_il2cpp/` | `field_set_value` | Optional `il2cpp_field_set_value` binding needed for the v3.6.6 bubble `_alphaSoftness` write; fake runtime implements it for tests. |
| `src/shell/host/config.{hpp,cpp}` | `EnableComicTextures`, URL normalization, `MigrateComicTextureDefault` | Plugin-owned split texture feed defaults; legacy `gkms_texture_data` URLs map to `gkms_texture_base`; existing comic directories enable the new toggle once when the key is absent. |
| `src/shell/data/updater.{hpp,cpp}` | `DownloadKind::Comic`, `InstallComicArchive*`, `ParseComicReleaseJson`, comic status row | Clean-room split-pack support: base updates preserve `texture2d/image/comic/`, comic updates only replace that directory, comic checks are manual by default. |
| `src/mirror/hooks/texture_hooks.cpp` | `RequestRefresh`, `ApplyPendingRefresh`, comic routing | Update workers only bump a revision atomic; GCHandle release happens on the next game-thread lookup. Comic misses are not cached while comic replacement is disabled. |

## Third-Party Dependencies

| Library | Location | Version | License | Source |
| --- | --- | --- | --- | --- |
| `miniz` | `third_party/miniz/` | `3.0.2` | MIT | `richgel999/miniz` official release archive |
| `nlohmann/json` | `../../GkmCore/deps/nlohmann/include` (override via `GKM_LOCALIZATION_NLOHMANN_INCLUDE_DIR`) | Host-provided | MIT | GkmCore `deps/nlohmann` |

## Agent Sync & Verification Checklist

1. Inspect the upstream diff between `56957a6` and the target release in a detached upstream worktree.
2. Port changes into `src/mirror/engine/` and `src/mirror/hooks/`, keeping upstream structure intact and updating all `// LOCAL PATCH:` markers and tables in this file.
3. Build Release with `/W4` (0 warnings, 0 errors):
   `cmake -S . -B build && cmake --build build --config Release --parallel`
4. Run all automated suites via CTest (`ctest --test-dir build -C Release --output-on-failure`):
   - **Unit (`tests/unit/`)**: `loc_unit_config`, `loc_unit_version`, `loc_unit_zip_archive`, `loc_unit_updater`, `loc_unit_il2cpp_api`, `loc_unit_dll_api`
   - **L1 Differential & Parity (`tests/differential/`)**: `text_spacing_tests`, `voice_subtitle_tests`, `description_order_tests`, `string_parser_tests`, `local_dictionary_tests`, `master_rules_tests`, `upstream_differential_tests` (must report `0 mismatches`, including real-data parity when `local-files` is present)
   - **L2 Fake-IL2CPP (`tests/fake_il2cpp/`)**: `loc_fake_il2cpp_smoke`, `loc_fake_core_hooks`, `loc_fake_description_hooks`, `loc_fake_voice_subtitle_hooks`
5. Verify exports (`dumpbin /exports build\Release\gkms-localization.dll` shows **only** `GkmLocalizationGetApi`) and confirm `GkmCore` host integration tests (`localization_host_integration`) pass.
6. Run the minimal 4-item in-game sanity check:
   - **Startup & Settings**: plugin loads cleanly, 8th Localization section toggles persist, no log errors or crashes.
   - **Text, Master & Font**: UI/i18n/generic/master text localized, Chinese glyph atlas renders cleanly without missing glyphs or stutter.
   - **v3.6.5 Description Order & Spacing**: skill/card descriptions reorder cleanly with clickable references intact; ADV horizontal body/ruby spacing looks balanced.
   - **v3.6.6 Bubbles, Textures & Data**: bubble glass PNG renders with native blur or semi-transparent fallback; split base/comic texture updates keep comics on base refresh; `pCardTypes.json` stays out of generic translations.
   - **Voice Subtitles & Textures**: home/dearness/costume/schedule/login bubbles appear and suppress cleanly during ADV; custom textures replace without stutter.

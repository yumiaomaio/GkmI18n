#pragma once

namespace GkmLocalization::MirrorHooks::Spacing {

// Installs TMP preferred-values and GenerateTextMesh hooks.
// Does NOT hook ADVEngine.OnPlay directly (GkmCore forwards it via OnAdvPlay/OnAdvStop).
int InstallHooks();

// Invoked by mirror_entry when host fires onAdvPlay / onAdvStop.
void OnAdvPlay(void* advEngine) noexcept;
void OnAdvStop(void* advEngine) noexcept;

// Clears cached metadata and active ADV label registrations.
void Reset() noexcept;

} // namespace GkmLocalization::MirrorHooks::Spacing

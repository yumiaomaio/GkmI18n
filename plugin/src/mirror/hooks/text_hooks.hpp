#pragma once

namespace GkmLocalization::MirrorHooks::Text {

// Installs core text, UI, and Octo resource hooks. Returns the number of hooks installed.
int InstallHooks();

// Clears cached MethodInfo pointers and original function pointers.
void Reset() noexcept;

} // namespace GkmLocalization::MirrorHooks::Text

#pragma once

#include <string_view>

namespace GkmLocalization::MirrorHooks::Master {

// Installs Google.Protobuf.MessageExtensions.MergeFrom hook (wildcard span match).
int InstallHooks();

// Applies master translations to a deserialized protobuf message item.
void LocalizeMasterItem(void* item, std::string_view tableName);

// Links a master table description list getter result into DescriptionOrigins.
void RegisterDescriptionList(
    void* item,
    std::string_view table,
    std::string_view field,
    void* list
) noexcept;

// Clears cached FieldController accessors, ListView methods, and enum maps.
void Reset() noexcept;

} // namespace GkmLocalization::MirrorHooks::Master

#pragma once

#include <I18n.h>

#include <cstddef>
#include <cstdint>

// Developer is nested under System rather than shown in the root list.
enum class SettingsSection : uint8_t { General, Display, Reader, Controls, Library, Network, Developer, End };

inline constexpr size_t ROOT_SETTINGS_SECTION_COUNT = static_cast<size_t>(SettingsSection::Developer);
inline constexpr size_t SETTINGS_SECTION_COUNT = static_cast<size_t>(SettingsSection::End);

inline constexpr StrId SETTINGS_SECTION_TITLES[SETTINGS_SECTION_COUNT] = {
    StrId::STR_SETTINGS_GENERAL, StrId::STR_CAT_DISPLAY,      StrId::STR_CAT_READER,         StrId::STR_CAT_CONTROLS,
    StrId::STR_LIBRARY,          StrId::STR_SETTINGS_NETWORK, StrId::STR_DEVELOPER_SETTINGS,
};

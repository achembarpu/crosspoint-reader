#pragma once

#include <string>

// Temporary guard for legacy consumers during ownership migration. It never
// grants access to registered owners, whose content has not yet been verified.
namespace bookowneraccess {
bool mayUseLegacyState(const std::string& path);
}

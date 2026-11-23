#pragma once

#include <string>

namespace bookmove {

enum class Result { Moved, Conflict, Failed, RecoveryRequired };
enum class Recovery { Ready, Required };

bool isBook(const char* path);
Result move(const std::string& source, const std::string& destination);
Recovery recover();
// Only after the user has resolved and retained the book and reading-state copies.
bool discardPendingRecord();
bool pendingInfo(std::string& destination, std::string& directory);

}  // namespace bookmove

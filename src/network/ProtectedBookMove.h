#pragma once

#include <string>

// Copies a book and its path-keyed reading state before removing the source.
// An interrupted move is gated until the user recovers the retained copies.
namespace protectedbookmove {
enum class Result { Moved, NotStarted, RecoveryRequired };
Result move(const std::string& source, const std::string& destination);
bool hasPending();
bool pendingInfo(std::string& destination, std::string& recoveryDirectory);
bool discardPendingRecord();
}  // namespace protectedbookmove

#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <string>

// A single, recoverable replacement of an existing file. The caller must
// exclude other readers/writers from begin through finish or recovery.
class ProtectedFileReplacement {
 public:
  using Invalidate = bool (*)(const std::string&);
  using CheckAbsent = bool (*)(const std::string&);
  enum class BeginResult { Ready, NotStarted, RecoveryRequired };
  enum class Result { Installed, NotInstalled, InstalledCleanupPending, RecoveryRequired };
  enum class RecoveryResult { NoPending, Recovered, RecoveryRequired };

  BeginResult begin(const std::string& destination, bool destinationExisted, CheckAbsent checkAbsent = nullptr);
  HalFile& stagedFile() { return staged; }
  Result finish(Invalidate invalidate, CheckAbsent checkAbsent = nullptr);
  void abort();
  static RecoveryResult recover(Invalidate invalidate, CheckAbsent checkAbsent = nullptr);
  // Returns false if the durable record is missing or cannot be validated.
  static bool pendingInfo(std::string& destination, std::string& privateDirectory);
  // Call only after manual recovery and checked invalidation of every derived cache.
  static bool discardPendingRecord();

 private:
  HalFile staged;
  bool active = false;
};

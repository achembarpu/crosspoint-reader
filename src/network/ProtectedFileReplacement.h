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
  using ValidateStage = bool (*)(const char*, void*);
  using Progress = void (*)(void*);
  using PrePublish = bool (*)(const std::string&);
  enum class BeginResult { Ready, NotStarted, RecoveryRequired };
  enum class Result { Installed, Unchanged, StateConflict, NotInstalled, InstalledCleanupPending, RecoveryRequired };
  enum class RecoveryResult { NoPending, Recovered, RecoveryRequired };

  BeginResult begin(const std::string& destination, bool destinationExisted, CheckAbsent checkAbsent = nullptr);
  HalFile& stagedFile() { return staged; }
  bool validateStaged(ValidateStage validate, void* context);
  Result finish(Invalidate invalidate, CheckAbsent checkAbsent = nullptr, Progress progress = nullptr,
                void* progressContext = nullptr, PrePublish prePublish = nullptr);
  // Web transfers can replace a book only when its reading state is absent.
  // An exact copy keeps the current file, layout and reading state untouched.
  Result finishWebTransfer(Invalidate invalidate, CheckAbsent checkAbsent);
  void abort();
  static RecoveryResult recover(Invalidate invalidate, CheckAbsent checkAbsent = nullptr);
  // Includes unreadable state: callers must preserve files while unsure.
  static bool hasPending();
  // Returns false if the durable record is missing or cannot be validated.
  static bool pendingInfo(std::string& destination, std::string& privateDirectory);
  // Call only after manual recovery and checked invalidation of every derived cache.
  static bool discardPendingRecord();

 private:
  Result finishImpl(Invalidate invalidate, CheckAbsent checkAbsent, Progress progress, void* progressContext,
                    PrePublish prePublish, bool guardWebBooks);
  HalFile staged;
  bool active = false;
};

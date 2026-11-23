#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

// Two-file LCP installation. Public paths are only written after both private
// files are complete and the durable record says recovery must roll forward.
class LcpInstallJournal {
 public:
  enum class Recovery { NoPending, Recovered, RecoveryRequired };

  ~LcpInstallJournal() { abort(); }
  LcpInstallJournal() = default;
  LcpInstallJournal(const LcpInstallJournal&) = delete;
  LcpInstallJournal& operator=(const LcpInstallJournal&) = delete;

  bool begin(const std::string& destination);
  const std::string& stagedBook() const { return stagedBook_; }
  bool stageKey(const uint8_t* key, size_t keySize, int64_t expiresAt);
  bool commit();
  void abort();

  static Recovery recover();
  static bool hasPending();
  static bool pendingInfo(std::string& destination, std::string& directory);
  // Only after the user has retained/recovered the identified files.
  static bool discardPendingRecord();

 private:
  std::string stagedBook_;
  bool preparing_ = false;
  bool reserved_ = false;
};

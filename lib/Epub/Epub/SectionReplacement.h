#pragma once

namespace sectionCache {

enum class FileRelation { Different, SameOrUnknown };
enum class RecoveryResult { Absent, Unavailable };

// These recovery filenames have no ownership receipt. Never rename or
// delete them merely because they resemble an interrupted section write.
template <typename Store, typename Path, typename Backup>
RecoveryResult recoverBackup(Store& storage, const Path& path, const Backup& backup) {
  return storage.definitelyAbsentBoth(path, backup) ? RecoveryResult::Absent : RecoveryResult::Unavailable;
}

template <typename Store, typename Path, typename Backup, typename Temp>
bool prepareReplacement(Store& storage, const Path&, const Backup& backup, const Temp& temp) {
  return storage.definitelyAbsentBoth(backup, temp);
}

}  // namespace sectionCache

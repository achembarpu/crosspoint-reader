#pragma once

namespace sectionCache {

enum class FileRelation { Different, SameOrUnknown };
enum class RecoveryResult { Restored, Absent, Unavailable };

// A failed FAT rename may have changed either directory entry. Leave every
// surviving file in place unless a completed operation proves it is safe.
template <typename Store, typename Path, typename Backup>
RecoveryResult recoverBackup(Store& storage, const Path& path, const Backup& backup) {
  if (storage.definitelyAbsentBoth(path, backup)) return RecoveryResult::Absent;
  if (!storage.definitelyAbsent(path)) return RecoveryResult::Unavailable;
  if (!storage.exists(backup)) {
    return storage.definitelyAbsent(backup) ? RecoveryResult::Absent : RecoveryResult::Unavailable;
  }
  return storage.rename(backup, path) ? RecoveryResult::Restored : RecoveryResult::Unavailable;
}

// Preserve legacy backups and refuse to remove a temp that may share the
// canonical file's allocation after an interrupted rename.
template <typename Store, typename Path, typename Backup, typename Temp>
bool prepareReplacement(Store& storage, const Path& path, const Backup& backup, const Temp& temp) {
  if (!storage.definitelyAbsent(backup)) return false;
  if (storage.definitelyAbsent(temp)) return true;
  if (!storage.exists(temp)) return false;
  if (storage.exists(path)) {
    if (storage.relation(path, temp) != FileRelation::Different) return false;
  } else if (!storage.definitelyAbsent(path)) {
    return false;
  }
  return storage.remove(temp);
}

}  // namespace sectionCache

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

template <typename Store, typename Path, typename Backup, typename Temp>
bool prepareReplacement(Store& storage, const Path& path, const Backup& backup, const Temp& temp,
                        bool backupDiscardable) {
  const bool backupAbsent = storage.definitelyAbsent(backup);
  const bool tempAbsent = storage.definitelyAbsent(temp);
  if (backupAbsent && tempAbsent) return true;
  const bool hasBackup = !backupAbsent && storage.exists(backup);
  const bool hasTemp = !tempAbsent && storage.exists(temp);
  if ((!backupAbsent && !hasBackup) || (!tempAbsent && !hasTemp)) return false;
  const bool hasCurrent = storage.exists(path);
  if (!hasCurrent && !storage.definitelyAbsent(path)) return false;

  if (hasBackup && (!backupDiscardable || !hasCurrent || storage.relation(path, backup) != FileRelation::Different))
    return false;
  if (hasTemp && hasCurrent && storage.relation(path, temp) != FileRelation::Different) return false;
  if (hasBackup && hasTemp && storage.relation(backup, temp) != FileRelation::Different) return false;
  if (hasTemp && !storage.remove(temp)) return false;
  return !hasBackup || storage.remove(backup);
}

template <typename Store, typename Path, typename Backup, typename Temp>
bool publishReplacement(Store& storage, const Path& path, const Backup& backup, const Temp& temp) {
  const bool hadCurrent = storage.exists(path);
  if (hadCurrent && !storage.rename(path, backup)) return false;
  if (!storage.rename(temp, path)) {
    // Only try a rollback when the destination is definitely absent. A
    // failed rename can also have created a second name for the same data.
    if (hadCurrent && storage.definitelyAbsent(path)) storage.rename(backup, path);
    return false;
  }
  if (hadCurrent) storage.remove(backup);
  return true;
}

}  // namespace sectionCache

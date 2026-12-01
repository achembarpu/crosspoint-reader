#pragma once

#include <string>

// Clears the reading cache for a book file if its extension is recognised
// (EPUB, XTC, or TXT). Does nothing for other file types.
void clearBookCache(const std::string& path);

// Call after the file at `path` is replaced or removed. If it is a custom sleep
// image (/sleep.bmp, or a file in /sleep or /.sleep), removes the converted
// copies in /.crosspoint so the next sleep converts it again.
void sleepImageChanged(const char* path);
// Invalidate only generated converted sleep images before changing a sleep source.
// Returns false if the cache cannot be checked or removed.
bool invalidateSleepImageCache(const std::string& path);

// Clear generated data in a known per-book cache directory while preserving
// progress, temporary progress, link state, and unknown files. Active section
// work and cache file handles must be stopped before calling; failure may leave only
// some derived data removed, but does not remove user state.
bool clearBookDerivedCache(const std::string& cacheRoot);

// Only for an already-gated book replacement. The caller must exclude readers
// and keep a durable recovery record until replacement completes.
bool invalidateBookDerivedCache(const std::string& path);

// Recovery after the affected path is unreadable: remove only known derived
// files from every generated book-cache directory and root image caches, preserving saved state.
// The caller must hold exclusive storage access and retain the recovery record
// unless this returns true.
bool invalidateAllBookDerivedCaches();

// Returns true if the directory name matches a book cache entry.
bool isBookCacheDirectoryName(const char* name);

// Delete a local book and its local clipping state after the file is removed.
bool removeBookFile(const std::string& path);

// Removes recognized generated image caches, preserving book state and original user files.
bool clearAllImageCaches();

// Remove only the generated JPEG sleep-image scratch files.
bool clearSleepImageScratch();

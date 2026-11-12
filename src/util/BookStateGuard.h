#pragma once

#include <string>

// The caller must hold ExclusiveStorage through this check and exclusive
// admission of the new book. Unknown or colliding legacy state is not absent.
bool bookStateDefinitelyAbsent(const std::string& path);

// As above but the caller must first verify the existing book's identity.
// Its reader state and sidecars must still be absent.
bool bookStateDefinitelyAbsentExceptBook(const std::string& path);

// The caller must independently verify the existing book and key identities.
// Their other reader state and sidecars must still be absent.
bool bookStateDefinitelyAbsentExceptBookAndKey(const std::string& path);

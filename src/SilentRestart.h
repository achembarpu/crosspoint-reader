#pragma once

// ESP.restart() with an RTC flag carrying the destination and live frontlight.
void silentRestartByUser();
void silentRestartToReader();

// Reboots immediately after an activity releases exclusive raw storage. The
// RTC target ensures setup() lands on Home instead of resuming a reader.
void restartToHomeAfterStorageHandoff();

#pragma once

namespace HalPiccoRecovery {

enum class SelectionResult {
  Unavailable,
  SelectionUncertain,
  Selected,
};

// A selection attempt may change persistent boot metadata even on failure.
SelectionResult select();
bool selectionUncertain();

}  // namespace HalPiccoRecovery

#pragma once

constexpr int LYRA_PROGRESS_GAP = 12;
constexpr int LYRA_BAR_GAP = 2;
constexpr int LYRA_BAR_HEIGHT = 4;

// Keep the full title, author and indicator within the existing tile.
constexpr bool lyraProgressFits(int progress, int width, int labelWidth, int tileHeight, int titleHeight,
                                int authorHeight, int smallLineHeight) {
  constexpr int tilePadding = 8;
  return progress >= 0 && progress <= 100 && width >= 3 && width >= labelWidth && smallLineHeight > 0 &&
         tileHeight >= 2 * tilePadding + titleHeight + authorHeight + LYRA_PROGRESS_GAP + smallLineHeight +
                           LYRA_BAR_GAP + LYRA_BAR_HEIGHT;
}

#include "SudokuActivity.h"

#include <Arduino.h>
#include <GfxRenderer.h>
#include <HalStorage.h>
#include <I18n.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

#include "MappedInputManager.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "util/HeaderDateUtils.h"

namespace {
constexpr int CELLS = 81;
constexpr char SAVE_DIR[] = "/.crosspoint";
constexpr char SAVE_PATH[] = "/.crosspoint/sudoku.sav";
constexpr uint8_t SAVE_MAGIC[4] = {'S', 'D', 'K', '1'};
constexpr size_t SAVE_SIZE = 4 + 1 + CELLS * 3;
constexpr unsigned long HINT_HOLD_MS = 700;

// Clues left on the board per difficulty (the generator stops as soon as it
// reaches this, or earlier if removing more would break uniqueness).
constexpr int TARGET_CLUES[3] = {40, 32, 26};

struct Rng {
  uint32_t state;
  uint32_t next() {
    state ^= state << 13;
    state ^= state >> 17;
    state ^= state << 5;
    return state;
  }
  int below(const int n) { return static_cast<int>(next() % static_cast<uint32_t>(n)); }
};

inline int rowOf(const int index) { return index / 9; }
inline int colOf(const int index) { return index % 9; }
inline int boxOf(const int index) { return (index / 27) * 3 + (index % 9) / 3; }

// Backtracking solver over candidate bitmasks (bit d set = digit d used).
// Always branches on the cell with the fewest candidates.
struct Solver {
  uint8_t grid[CELLS];
  uint16_t rowUsed[9];
  uint16_t colUsed[9];
  uint16_t boxUsed[9];
  Rng* rng = nullptr;  // non-null: try digits in random order
  long nodes = 0;
  long budget = 0;
  bool aborted = false;
  uint8_t* firstSolution = nullptr;
  bool haveFirst = false;

  void init(const uint8_t* start) {
    std::memset(rowUsed, 0, sizeof(rowUsed));
    std::memset(colUsed, 0, sizeof(colUsed));
    std::memset(boxUsed, 0, sizeof(boxUsed));
    for (int i = 0; i < CELLS; ++i) {
      grid[i] = start[i];
      if (start[i] != 0) {
        const uint16_t bit = static_cast<uint16_t>(1U << start[i]);
        rowUsed[rowOf(i)] |= bit;
        colUsed[colOf(i)] |= bit;
        boxUsed[boxOf(i)] |= bit;
      }
    }
  }

  // Counts solutions, stopping once `limit` are found.
  int count(const int limit) {
    if (++nodes > budget) {
      aborted = true;
      return limit;
    }

    int best = -1;
    uint16_t bestMask = 0;
    int bestCount = 10;
    for (int i = 0; i < CELLS; ++i) {
      if (grid[i] != 0) continue;
      const uint16_t used = static_cast<uint16_t>(rowUsed[rowOf(i)] | colUsed[colOf(i)] | boxUsed[boxOf(i)]);
      const uint16_t candidates = static_cast<uint16_t>(~used & 0x3FE);
      const int n = __builtin_popcount(candidates);
      if (n == 0) return 0;
      if (n < bestCount) {
        best = i;
        bestMask = candidates;
        bestCount = n;
        if (n == 1) break;
      }
    }

    if (best < 0) {
      if (firstSolution != nullptr && !haveFirst) {
        std::memcpy(firstSolution, grid, CELLS);
        haveFirst = true;
      }
      return 1;
    }

    uint8_t digits[9];
    int n = 0;
    for (int d = 1; d <= 9; ++d) {
      if (bestMask & (1U << d)) digits[n++] = static_cast<uint8_t>(d);
    }
    if (rng != nullptr) {
      for (int i = n - 1; i > 0; --i) std::swap(digits[i], digits[rng->below(i + 1)]);
    }

    int total = 0;
    for (int k = 0; k < n; ++k) {
      const int d = digits[k];
      const uint16_t bit = static_cast<uint16_t>(1U << d);
      grid[best] = static_cast<uint8_t>(d);
      rowUsed[rowOf(best)] |= bit;
      colUsed[colOf(best)] |= bit;
      boxUsed[boxOf(best)] |= bit;

      total += count(limit - total);

      grid[best] = 0;
      rowUsed[rowOf(best)] &= static_cast<uint16_t>(~bit);
      colUsed[colOf(best)] &= static_cast<uint16_t>(~bit);
      boxUsed[boxOf(best)] &= static_cast<uint16_t>(~bit);
      if (total >= limit || aborted) break;
    }
    return total;
  }
};

// Builds a puzzle with exactly one solution. Returns false if no full grid
// could be produced (should not happen; the caller retries with a new seed).
bool generatePuzzle(const int difficultyIndex, const uint32_t seed, uint8_t* givenOut, uint8_t* solutionOut) {
  Rng rng{seed == 0 ? 0x9E3779B9U : seed};

  uint8_t empty[CELLS] = {};
  Solver fill;
  fill.init(empty);
  fill.rng = &rng;
  fill.budget = 200000;
  fill.firstSolution = solutionOut;
  if (fill.count(1) != 1 || !fill.haveFirst) return false;

  std::memcpy(givenOut, solutionOut, CELLS);

  uint8_t order[CELLS];
  for (int i = 0; i < CELLS; ++i) order[i] = static_cast<uint8_t>(i);
  for (int i = CELLS - 1; i > 0; --i) std::swap(order[i], order[rng.below(i + 1)]);

  const int target = TARGET_CLUES[std::clamp(difficultyIndex, 0, 2)];
  int clues = CELLS;
  for (int k = 0; k < CELLS && clues > target; ++k) {
    const int index = order[k];
    const uint8_t kept = givenOut[index];
    givenOut[index] = 0;

    Solver check;
    check.init(givenOut);
    check.budget = 40000;
    const int solutions = check.count(2);
    if (solutions != 1 || check.aborted) {
      givenOut[index] = kept;  // removing it makes the puzzle ambiguous
    } else {
      --clues;
    }
  }
  return true;
}
}  // namespace

const char* SudokuActivity::difficultyName(const Difficulty level) const {
  switch (level) {
    case Difficulty::Easy:
      return tr(STR_SUDOKU_EASY);
    case Difficulty::Medium:
      return tr(STR_SUDOKU_MEDIUM);
    case Difficulty::Hard:
      return tr(STR_SUDOKU_HARD);
  }
  return "";
}

void SudokuActivity::onEnter() {
  Activity::onEnter();
  screen = Screen::Menu;
  picking = false;
  hasSavedGame = loadGame();
  menuIndex = 0;
  requestUpdate();
}

void SudokuActivity::onExit() {
  if (screen == Screen::Playing) saveGame();
  Activity::onExit();
}

// ---------------------------------------------------------------- game state

void SudokuActivity::startNewGame(const Difficulty level) {
  difficulty = level;
  uint32_t seed = micros() ^ (millis() * 2654435761U);
  for (int attempt = 0; attempt < 5; ++attempt) {
    if (generatePuzzle(static_cast<int>(level), seed, given, solution)) {
      std::memcpy(cells, given, CELLS);
      cursor = 0;
      for (int i = 0; i < CELLS; ++i) {
        if (given[i] == 0) {
          cursor = i;
          break;
        }
      }
      picking = false;
      screen = Screen::Playing;
      saveGame();
      return;
    }
    seed = seed * 1664525U + 1013904223U;
  }
  // Could not generate (practically unreachable): go back to the menu.
  screen = Screen::Menu;
}

bool SudokuActivity::isSolved() const {
  for (int i = 0; i < CELLS; ++i) {
    if (cells[i] != solution[i]) return false;
  }
  return true;
}

bool SudokuActivity::hasConflict(const int index) const {
  const uint8_t value = cells[index];
  if (value == 0) return false;
  for (int other = 0; other < CELLS; ++other) {
    if (other == index || cells[other] != value) continue;
    if (rowOf(other) == rowOf(index) || colOf(other) == colOf(index) || boxOf(other) == boxOf(index)) return true;
  }
  return false;
}

int SudokuActivity::emptyCount() const {
  int count = 0;
  for (int i = 0; i < CELLS; ++i) {
    if (cells[i] == 0) ++count;
  }
  return count;
}

void SudokuActivity::placeDigit(const int digit) {
  if (given[cursor] != 0) return;
  if (cells[cursor] == digit) return;
  cells[cursor] = static_cast<uint8_t>(digit);
  if (isSolved()) {
    deleteSave();
    screen = Screen::Solved;
  } else {
    saveGame();
  }
}

void SudokuActivity::saveGame() const {
  uint8_t buffer[SAVE_SIZE];
  std::memcpy(buffer, SAVE_MAGIC, 4);
  buffer[4] = static_cast<uint8_t>(difficulty);
  std::memcpy(buffer + 5, given, CELLS);
  std::memcpy(buffer + 5 + CELLS, solution, CELLS);
  std::memcpy(buffer + 5 + 2 * CELLS, cells, CELLS);

  Storage.ensureDirectoryExists(SAVE_DIR);
  HalFile file;
  if (!Storage.openFileForWrite("SDK", SAVE_PATH, file)) return;
  file.write(buffer, SAVE_SIZE);
  file.close();
}

void SudokuActivity::deleteSave() {
  if (Storage.exists(SAVE_PATH)) Storage.remove(SAVE_PATH);
}

bool SudokuActivity::loadGame() {
  if (!Storage.exists(SAVE_PATH)) return false;
  HalFile file;
  if (!Storage.openFileForRead("SDK", SAVE_PATH, file)) return false;

  uint8_t buffer[SAVE_SIZE];
  const int read = file.read(buffer, SAVE_SIZE);
  file.close();
  if (read != static_cast<int>(SAVE_SIZE) || std::memcmp(buffer, SAVE_MAGIC, 4) != 0 || buffer[4] > 2) return false;

  const uint8_t* savedGiven = buffer + 5;
  const uint8_t* savedSolution = buffer + 5 + CELLS;
  const uint8_t* savedCells = buffer + 5 + 2 * CELLS;
  for (int i = 0; i < CELLS; ++i) {
    if (savedSolution[i] < 1 || savedSolution[i] > 9 || savedCells[i] > 9 || savedGiven[i] > 9) return false;
    if (savedGiven[i] != 0 && (savedGiven[i] != savedSolution[i] || savedCells[i] != savedGiven[i])) return false;
  }

  difficulty = static_cast<Difficulty>(buffer[4]);
  std::memcpy(given, savedGiven, CELLS);
  std::memcpy(solution, savedSolution, CELLS);
  std::memcpy(cells, savedCells, CELLS);
  return !isSolved();
}

// --------------------------------------------------------------------- input

void SudokuActivity::loop() {
  switch (screen) {
    case Screen::Menu:
      handleMenuInput();
      break;
    case Screen::Playing:
      handlePlayInput();
      break;
    case Screen::Solved:
      if (mappedInput.wasReleased(MappedInputManager::Button::Back) ||
          mappedInput.wasReleased(MappedInputManager::Button::Confirm)) {
        screen = Screen::Menu;
        hasSavedGame = false;
        menuIndex = 0;
        requestUpdate();
      }
      break;
    case Screen::Generating:
      break;
  }
}

void SudokuActivity::handleMenuInput() {
  using Button = MappedInputManager::Button;
  const int count = menuEntryCount();

  if (mappedInput.wasReleased(Button::Back)) {
    finish();
    return;
  }
  if (mappedInput.wasReleased(Button::Up) || mappedInput.wasReleased(Button::Left)) {
    menuIndex = (menuIndex + count - 1) % count;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(Button::Down) || mappedInput.wasReleased(Button::Right)) {
    menuIndex = (menuIndex + 1) % count;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(Button::Confirm)) {
    const int entry = menuEntryAt(menuIndex);
    if (entry < 0) {
      screen = Screen::Playing;
      picking = false;
      cursor = 0;
      for (int i = 0; i < CELLS; ++i) {
        if (given[i] == 0) {
          cursor = i;
          break;
        }
      }
      requestUpdate();
      return;
    }
    // Generation blocks for a moment; show the notice first.
    screen = Screen::Generating;
    requestUpdateAndWait();
    startNewGame(static_cast<Difficulty>(entry));
    hasSavedGame = false;
    requestUpdate();
  }
}

void SudokuActivity::handlePlayInput() {
  using Button = MappedInputManager::Button;

  if (picking) {
    if (mappedInput.wasReleased(Button::Back)) {
      picking = false;
      requestUpdate();
      return;
    }
    if (mappedInput.wasReleased(Button::Left) || mappedInput.wasReleased(Button::Up)) {
      pickDigit = (pickDigit + 9) % 10;
      requestUpdate();
      return;
    }
    if (mappedInput.wasReleased(Button::Right) || mappedInput.wasReleased(Button::Down)) {
      pickDigit = (pickDigit + 1) % 10;
      requestUpdate();
      return;
    }
    if (mappedInput.wasReleased(Button::Confirm)) {
      picking = false;
      placeDigit(pickDigit);
      requestUpdate();
    }
    return;
  }

  // Hold Select: reveal the correct digit for the current cell.
  if (mappedInput.wasLongPressed(Button::Confirm, HINT_HOLD_MS)) {
    if (given[cursor] == 0 && cells[cursor] != solution[cursor]) {
      placeDigit(solution[cursor]);
      requestUpdate();
    }
    return;
  }

  if (mappedInput.wasReleased(Button::Back)) {
    saveGame();
    finish();
    return;
  }
  if (mappedInput.wasReleased(Button::Left)) {
    cursor = (cursor + CELLS - 1) % CELLS;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(Button::Right)) {
    cursor = (cursor + 1) % CELLS;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(Button::Up)) {
    cursor = (cursor + CELLS - 9) % CELLS;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(Button::Down)) {
    cursor = (cursor + 9) % CELLS;
    requestUpdate();
    return;
  }
  if (mappedInput.wasReleased(Button::Confirm)) {
    if (given[cursor] == 0) {
      picking = true;
      pickDigit = cells[cursor] != 0 ? cells[cursor] : 1;
      requestUpdate();
    }
  }
}

// ------------------------------------------------------------------ drawing

void SudokuActivity::render(RenderLock&&) {
  renderer.clearScreen();

  switch (screen) {
    case Screen::Menu:
      renderMenu();
      break;
    case Screen::Generating: {
      HeaderDateUtils::drawHeaderWithDate(renderer, tr(STR_SUDOKU));
      const int pageHeight = renderer.getScreenHeight();
      renderer.drawCenteredText(UI_12_FONT_ID, pageHeight / 2 - renderer.getLineHeight(UI_12_FONT_ID) / 2,
                                tr(STR_SUDOKU_GENERATING), true, EpdFontFamily::BOLD);
      renderer.displayBuffer();
      break;
    }
    case Screen::Playing:
      renderBoard(picking);
      break;
    case Screen::Solved:
      renderBoard(false);
      break;
  }
}

void SudokuActivity::renderMenu() {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int sidePadding = metrics.contentSidePadding;
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  constexpr int rowHeight = 64;
  constexpr int rowGap = 8;

  HeaderDateUtils::drawHeaderWithDate(renderer, tr(STR_SUDOKU));

  const int count = menuEntryCount();
  for (int i = 0; i < count; ++i) {
    const int entry = menuEntryAt(i);
    const int y = contentTop + i * (rowHeight + rowGap);
    const bool selected = i == menuIndex;
    const int rowWidth = pageWidth - 2 * sidePadding;

    if (selected) {
      renderer.fillRect(sidePadding, y, rowWidth, rowHeight, true);
    } else {
      renderer.drawRect(sidePadding, y, rowWidth, rowHeight, 1, true);
    }

    std::string label;
    if (entry < 0) {
      label = std::string(tr(STR_SUDOKU_CONTINUE)) + " - " + difficultyName(difficulty);
    } else {
      label = difficultyName(static_cast<Difficulty>(entry));
    }
    const int textY = y + (rowHeight - renderer.getLineHeight(UI_12_FONT_ID)) / 2;
    renderer.drawText(UI_12_FONT_ID, sidePadding + 16, textY, label.c_str(), !selected, EpdFontFamily::BOLD);
  }

  const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_SELECT), tr(STR_DIR_UP), tr(STR_DIR_DOWN));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}

void SudokuActivity::renderBoard(const bool withPicker) {
  const auto& metrics = UITheme::getInstance().getMetrics();
  const int pageWidth = renderer.getScreenWidth();
  const int pageHeight = renderer.getScreenHeight();
  const int contentTop = metrics.topPadding + metrics.headerHeight + metrics.verticalSpacing;
  const int contentBottom = pageHeight - metrics.buttonHintsHeight - metrics.verticalSpacing;

  HeaderDateUtils::drawHeaderWithDate(renderer, tr(STR_SUDOKU));

  // Layout: board, one status line, digit picker row.
  const int lineHeight = renderer.getLineHeight(UI_10_FONT_ID);
  const int pickerHeight = 48;
  const int gap = 8;
  const int availableHeight = contentBottom - contentTop - pickerHeight - lineHeight - 2 * gap;
  const int boardLimit = std::min(pageWidth - 2 * std::max(8, metrics.contentSidePadding / 2), availableHeight);
  const int cell = std::max(20, boardLimit / 9);
  const int boardSize = cell * 9;
  const int boardX = (pageWidth - boardSize) / 2;
  const int boardY = contentTop;

  const int cursorValue = cells[cursor];
  const int fontId = cell >= 44 ? UI_12_FONT_ID : UI_10_FONT_ID;
  const int fontHeight = renderer.getLineHeight(fontId);

  // Cells: highlight cursor row/column neighbours by same digit, then digits.
  for (int i = 0; i < CELLS; ++i) {
    const int x = boardX + colOf(i) * cell;
    const int y = boardY + rowOf(i) * cell;
    const bool isCursor = (i == cursor);
    if (isCursor) {
      renderer.fillRect(x, y, cell, cell, true);
    } else if (cursorValue != 0 && cells[i] == cursorValue) {
      renderer.fillRectDither(x + 1, y + 1, cell - 1, cell - 1, Color::LightGray);
    }

    const bool isGivenCell = given[i] != 0;
    const int value = (isCursor && picking) ? pickDigit : cells[i];
    if (value != 0) {
      char text[2] = {static_cast<char>('0' + value), '\0'};
      const auto style = isGivenCell ? EpdFontFamily::BOLD : EpdFontFamily::REGULAR;
      const int textWidth = renderer.getTextWidth(fontId, text, style);
      renderer.drawText(fontId, x + (cell - textWidth) / 2, y + (cell - fontHeight) / 2, text, !isCursor, style);
    }
    if (!isGivenCell && !isCursor && hasConflict(i)) {
      renderer.drawRect(x + 3, y + 3, cell - 5, cell - 5, 2, true);
    }
  }

  // Grid lines: thin between cells, thick between 3x3 boxes.
  for (int k = 0; k <= 9; ++k) {
    const bool thick = (k % 3) == 0;
    const int offset = k * cell;
    const int width = thick ? 3 : 1;
    const int start = thick ? offset - 1 : offset;
    renderer.fillRect(boardX + start, boardY - (thick ? 1 : 0), width, boardSize + (thick ? 3 : 1), true);
    renderer.fillRect(boardX - (thick ? 1 : 0), boardY + start, boardSize + (thick ? 3 : 1), width, true);
  }

  // Status line.
  char status[64];
  std::snprintf(status, sizeof(status), "%s  |  %d", difficultyName(difficulty), emptyCount());
  const int statusY = boardY + boardSize + gap;
  renderer.drawCenteredText(UI_10_FONT_ID, statusY, status, true, EpdFontFamily::REGULAR);

  // Digit picker (shown while choosing a digit), otherwise a short tip.
  const int pickerY = statusY + lineHeight + gap;
  if (withPicker) {
    const int slotWidth = boardSize / 10;
    for (int d = 0; d <= 9; ++d) {
      const int x = boardX + d * slotWidth;
      const bool selected = d == pickDigit;
      if (selected) {
        renderer.fillRect(x, pickerY, slotWidth, pickerHeight, true);
      } else {
        renderer.drawRect(x, pickerY, slotWidth, pickerHeight, 1, true);
      }
      char text[2] = {d == 0 ? 'x' : static_cast<char>('0' + d), '\0'};
      const int textWidth = renderer.getTextWidth(UI_12_FONT_ID, text, EpdFontFamily::BOLD);
      renderer.drawText(UI_12_FONT_ID, x + (slotWidth - textWidth) / 2,
                        pickerY + (pickerHeight - renderer.getLineHeight(UI_12_FONT_ID)) / 2, text, !selected,
                        EpdFontFamily::BOLD);
    }
  } else {
    renderer.drawCenteredText(SMALL_FONT_ID, pickerY + (pickerHeight - renderer.getLineHeight(SMALL_FONT_ID)) / 2,
                              tr(STR_SUDOKU_HINT_TIP), true, EpdFontFamily::REGULAR);
  }

  if (screen == Screen::Solved) {
    const auto labels = mappedInput.mapLabels(tr(STR_BACK), tr(STR_CONFIRM), "", "");
    GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
    GUI.drawPopup(renderer, tr(STR_SUDOKU_SOLVED));  // pushes the frame itself
    return;
  }

  const auto labels = mappedInput.mapLabels(withPicker ? tr(STR_CANCEL) : tr(STR_BACK),
                                            withPicker ? tr(STR_CONFIRM) : tr(STR_SELECT), tr(STR_DIR_LEFT),
                                            tr(STR_DIR_RIGHT));
  GUI.drawButtonHints(renderer, labels.btn1, labels.btn2, labels.btn3, labels.btn4);
  renderer.displayBuffer();
}

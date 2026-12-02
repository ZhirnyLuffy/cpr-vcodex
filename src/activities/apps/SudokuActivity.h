#pragma once

#include <cstdint>

#include "activities/Activity.h"

// Classic 9x9 Sudoku. Puzzles are generated on the device (unique solution),
// the running game is saved to the SD card after every move and can be
// continued later.
//
// Controls: Left/Right move the cursor one cell, Up/Down move it one row.
// Select opens the digit picker on an empty/user cell, Select again places the
// digit. Hold Select to reveal the correct digit for the current cell.
class SudokuActivity final : public Activity {
 public:
  explicit SudokuActivity(GfxRenderer& renderer, MappedInputManager& mappedInput)
      : Activity("Sudoku", renderer, mappedInput) {}

  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&&) override;

 private:
  static constexpr int CELLS = 81;
  enum class Screen : uint8_t { Menu, Generating, Playing, Solved };
  enum class Difficulty : uint8_t { Easy = 0, Medium = 1, Hard = 2 };

  Screen screen = Screen::Menu;
  Difficulty difficulty = Difficulty::Easy;

  // Menu: entry -1 = "Continue", 0..2 = a new game of that difficulty.
  bool hasSavedGame = false;
  int menuIndex = 0;

  uint8_t given[CELLS] = {};  // clues (0 = empty)
  uint8_t solution[CELLS] = {};
  uint8_t cells[CELLS] = {};  // current board (clues + user digits)
  int cursor = 0;
  bool picking = false;
  int pickDigit = 1;  // 0 = clear

  int menuEntryCount() const { return hasSavedGame ? 4 : 3; }
  int menuEntryAt(int index) const { return hasSavedGame ? index - 1 : index; }

  void startNewGame(Difficulty level);
  bool loadGame();
  void saveGame() const;
  static void deleteSave();
  bool isSolved() const;
  bool hasConflict(int index) const;
  int emptyCount() const;
  void placeDigit(int digit);

  void handleMenuInput();
  void handlePlayInput();
  void renderMenu();
  void renderBoard(bool withPicker);
  const char* difficultyName(Difficulty level) const;
};

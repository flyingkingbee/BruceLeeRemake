// Bruce Lee, a Windows port.
// Copyright (C) 2026 Jacob Marner
//
// This program is free software: you can redistribute it and/or modify
// it under the terms of the GNU General Public License as published by
// the Free Software Foundation, either version 3 of the License, or
// (at your option) any later version.
//
// This program is distributed in the hope that it will be useful,
// but WITHOUT ANY WARRANTY; without even the implied warranty of
// MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
// GNU General Public License for more details.
//
// You should have received a copy of the GNU General Public License
// along with this program. If not, see <https://www.gnu.org/licenses/>.
//
// No copyright is claimed over the original game, which is copyright 1984 Datasoft, Inc.

#pragma once

#include <string>

#include "pad.h"

// The in-game menu: Start on a pad or Esc opens it over any screen. It has
// a main page (Resume, Save Game, Load Game, Settings, Restart, Exit), the
// two slot pages, a settings page with every setting of the Settings
// window, and a YES / NO page. It is drawn into g.pixels with the score
// font while painting, and taken off again, like the PAUSED band.
//
// The menu holds no game state. While it is open main.cpp runs no logic
// frame and keeps the sound paused, so the game under it is exactly as it
// was, and a save made from the menu is the same as one made without it.

// What the menu asks the program to do. main.cpp fills these in.
struct GameMenuActions {
    bool (*canSave)() = nullptr;
    // Write or load a slot. False with a message on failure. A load that
    // succeeds has already closed the menu.
    bool (*save)(int slot, std::wstring& error) = nullptr;
    bool (*load)(int slot, std::wstring& error) = nullptr;
    void (*restart)() = nullptr;
    void (*exit)() = nullptr;
    void (*setFullScreen)(bool on) = nullptr;
    void (*setSound)(bool on) = nullptr;
    void (*resetTop)() = nullptr;
    // A setting changed. The Settings window, if open, shows it.
    void (*settingsChanged)() = nullptr;
    // Close the menu and go back to the game.
    void (*close)() = nullptr;
};
void SetGameMenuActions(const GameMenuActions& actions);

bool GameMenuOpen();
// Open on the main page with RESUME selected. Closing only hides it; the
// caller restores the game.
void ShowGameMenu();
void HideGameMenu();

enum class MenuMove { Up, Down, Left, Right, Choose, Back };
void GameMenuPress(MenuMove move);

// Both pads, once a logic frame. Directions repeat while held: after
// 400 ms, then every 100 ms. A and B act on a fresh press.
void GameMenuPads(const PadInput& pad1, const PadInput& pad2);

// Draw the open menu over g.pixels.
void DrawGameMenu();

// Test hook (MenuShot=): show a page with the cursor on a row. page is
// main, save, load, settings, or confirm. rollMs > 0 draws the START ROOM
// tumbler that many ms into a roll up from the value below.
bool GameMenuShowForTest(const std::string& page, int row, int rollMs);

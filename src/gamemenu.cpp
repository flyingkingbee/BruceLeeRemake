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

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include "gamemenu.h"

#include "config.h"
#include "front.h"
#include "game.h"
#include "room.h"
#include "savegame.h"
#include "ui.h"

#include <algorithm>
#include <string>
#include <vector>

namespace {

enum class Page { Main, Save, Load, Settings, Confirm };

// What a YES on the confirm page does.
enum class Ask { Restart, Exit, Replace };

// One row of a page. value is drawn right-aligned; arrows puts < > around it.
struct Row {
    std::string label;
    std::string value;
    bool enabled = true;
    bool arrows = false;
};

// Settings rows, in the Settings window's order.
enum SettingRow {
    kLives,
    kEnemies,
    kStartRoom,
    kTitle,
    kFix,
    kFull,
    kCrt,
    kCurve,
    kScanlines,
    kBlur,
    kVignette,
    kSound,
    kPad1,
    kPad2,
    kResetTop,
    kSettingsBack,
    kSettingRows,
};

constexpr int kMainRows = 6;
constexpr int kSlotRows = kSaveSlots + 2;  // quick, 1-8, BACK
constexpr ULONGLONG kRepeatDelayMs = 400;
constexpr ULONGLONG kRepeatMs = 100;
constexpr ULONGLONG kRollMs = 180;

GameMenuActions gActions;
bool gOpen = false;
Page gPage = Page::Main;
int gCursor = 0;
// Where each page's cursor was, so BACK returns to the row that opened it.
int gMainCursor = 0;
int gSlotCursor = 0;
int gSettingsCursor = 0;
std::string gMessage;

Ask gAsk = Ask::Restart;
Page gAskFrom = Page::Main;
int gAskSlot = 0;

// The controllers, read when the settings page opens.
GamepadList gPads;

// The START ROOM tumbler. The old value rolls out and the new one in.
int gRollFrom = 0;
int gRollDir = 0;  // +1 the digits move up, -1 down, 0 still
ULONGLONG gRollStart = 0;
int gRollTestMs = -1;

// Pad state for edges and repeats.
bool gPrevFire = false;
bool gPrevBack = false;
int gHeldDir = -1;  // MenuMove as int, or -1
ULONGLONG gHeldSince = 0;
ULONGLONG gLastRepeat = 0;

std::string Upper(const std::wstring& text) {
    std::string out;
    for (const wchar_t c : text) {
        if (c >= L'a' && c <= L'z') {
            out += static_cast<char>(c - 32);
        } else if (c >= 32 && c < 96) {
            out += static_cast<char>(c);
        } else if (c >= 96 && c < 127) {
            out += ' ';
        } else {
            out += '?';
        }
    }
    return out;
}

std::string Fit(std::string text, size_t width) {
    if (text.size() > width) {
        text.resize(width);
    }
    return text;
}

std::string OnOff(bool on) {
    return on ? "ON" : "OFF";
}

std::string Two(int n) {
    char text[8];
    wsprintfA(text, "%02d", n);
    return text;
}

bool CanSave() {
    return gActions.canSave != nullptr && gActions.canSave();
}

// "2026-11-26 14:32   Room 5   Completed 1" to fit 38 columns.
std::string SlotText(int slot) {
    if (!SlotUsed(slot)) {
        return "(EMPTY)";
    }
    std::string name = Upper(SlotName(slot));
    const auto squeeze = [&name](const std::string& from, const std::string& to) {
        const size_t at = name.find(from);
        if (at != std::string::npos) {
            name.replace(at, from.size(), to);
        }
    };
    squeeze("   ROOM ", "  ROOM ");
    squeeze("   COMPLETED ", "  DONE ");
    return name;
}

// 0 is NONE, 1.. the controllers in gPads.items.
int PadValue(int player) {
    const int active = player == 0 ? gPads.active : gPads.active2;
    if (active < 0 || active >= static_cast<int>(gPads.items.size())) {
        return 0;
    }
    return active + 1;
}

std::string PadText(int player) {
    if (gPads.items.empty()) {
        return "NONE FOUND";
    }
    const int value = PadValue(player);
    if (value == 0) {
        return "NONE";
    }
    return Fit(Upper(gPads.items[static_cast<size_t>(value - 1)].name), 10);
}

std::vector<Row> Rows() {
    std::vector<Row> rows;
    switch (gPage) {
    case Page::Main:
        rows.push_back({"RESUME", "", true, false});
        rows.push_back({"SAVE GAME", "", CanSave(), false});
        rows.push_back({"LOAD GAME", "", true, false});
        rows.push_back({"SETTINGS", "", true, false});
        rows.push_back({"RESTART", "", true, false});
        rows.push_back({"EXIT", "", true, false});
        break;
    case Page::Save:
    case Page::Load:
        for (int slot = 0; slot <= kSaveSlots; ++slot) {
            const std::string key = slot == 0 ? "Q" : std::string(1, static_cast<char>('0' + slot));
            const bool used = SlotUsed(slot);
            rows.push_back({key + "  " + SlotText(slot), "", gPage == Page::Save || used, false});
        }
        rows.push_back({"BACK", "", true, false});
        break;
    case Page::Settings: {
        const bool crt = gConfig.showCrtFilter;
        const bool pads = !gPads.items.empty();
        rows.push_back({"INFINITE LIVES", OnOff(gConfig.infiniteLives), true, false});
        rows.push_back({"ENEMIES CAN'T HIT BRUCE", OnOff(gConfig.enemiesCantHitBruce), true, false});
        rows.push_back({"START ROOM", Two(ClampedStartRoom()), true, true});
        rows.push_back({"SHOW TITLE SCREEN", OnOff(gConfig.showTitleScreen), true, false});
        rows.push_back({"FIX BUGS FROM ORIGINAL", OnOff(gConfig.fixBugsInOriginal), true, false});
        rows.push_back({"FULL SCREEN", OnOff(gConfig.fullScreen), true, false});
        rows.push_back({"CRT FILTER", OnOff(crt), true, false});
        rows.push_back({"  CURVE", OnOff(gConfig.crtCurve), crt, false});
        rows.push_back({"  SCANLINES", OnOff(gConfig.crtScanlines), crt, false});
        rows.push_back({"  BLUR", OnOff(gConfig.crtBlur), crt, false});
        rows.push_back({"  VIGNETTE", OnOff(gConfig.crtVignette), crt, false});
        rows.push_back({"SOUND", OnOff(gConfig.sound), true, false});
        rows.push_back({"PLAYER 1 PAD", PadText(0), pads, pads});
        rows.push_back({"PLAYER 2 PAD", PadText(1), pads, pads});
        rows.push_back({"RESET TOP SCORE", "", true, false});
        rows.push_back({"BACK", "", true, false});
        break;
    }
    case Page::Confirm:
        rows.push_back({"NO", "", true, false});
        rows.push_back({"YES", "", true, false});
        break;
    }
    return rows;
}

// The next row that can be chosen, from start in direction step, or start
// itself when none can.
int NextEnabled(const std::vector<Row>& rows, int start, int step) {
    const int n = static_cast<int>(rows.size());
    for (int i = 1; i <= n; ++i) {
        const int at = ((start + step * i) % n + n) % n;
        if (rows[static_cast<size_t>(at)].enabled) {
            return at;
        }
    }
    return start;
}

// Keep the cursor on a row that can be chosen after a page change.
void SettleCursor() {
    const std::vector<Row> rows = Rows();
    if (rows.empty()) {
        gCursor = 0;
        return;
    }
    if (gCursor < 0 || gCursor >= static_cast<int>(rows.size())) {
        gCursor = 0;
    }
    if (!rows[static_cast<size_t>(gCursor)].enabled) {
        gCursor = NextEnabled(rows, gCursor, 1);
    }
}

void Go(Page page, int cursor) {
    gPage = page;
    gCursor = cursor;
    gMessage.clear();
    if (page == Page::Settings) {
        gPads = SyncGamepads();
    }
    SettleCursor();
}

void AskFirst(Ask ask, int slot) {
    gAsk = ask;
    gAskFrom = gPage;
    gAskSlot = slot;
    if (gPage == Page::Main) {
        gMainCursor = gCursor;
    } else {
        gSlotCursor = gCursor;
    }
    Go(Page::Confirm, 0);
}

void Changed() {
    if (gActions.settingsChanged != nullptr) {
        gActions.settingsChanged();
    }
}

void StepRoom(int delta) {
    const int from = ClampedStartRoom();
    const int to = from + delta;
    if (to < 0 || to >= kRoomCount) {
        return;
    }
    gConfig.startRoom = to;
    gRollFrom = from;
    gRollDir = delta;
    gRollStart = GetTickCount64();
    Changed();
}

void StepPad(int player, int delta) {
    if (gPads.items.empty()) {
        return;
    }
    const int count = static_cast<int>(gPads.items.size()) + 1;
    const int value = ((PadValue(player) + delta) % count + count) % count;
    const std::wstring id = value == 0 ? std::wstring(kGamepadNone) : gPads.items[static_cast<size_t>(value - 1)].id;
    ChooseGamepad(player, id, gPads.items);
    gPads = SyncGamepads();
    Changed();
}

void Flip(bool& setting) {
    setting = !setting;
    Changed();
}

// Left, right, or A on a settings row. delta is -1, +1, or 0 for A.
void ChangeSetting(int row, int delta) {
    switch (row) {
    case kLives:
        Flip(gConfig.infiniteLives);
        break;
    case kEnemies:
        Flip(gConfig.enemiesCantHitBruce);
        break;
    case kStartRoom:
        StepRoom(delta == 0 ? 1 : delta);
        break;
    case kTitle:
        Flip(gConfig.showTitleScreen);
        break;
    case kFix:
        Flip(gConfig.fixBugsInOriginal);
        break;
    case kFull:
        if (gActions.setFullScreen != nullptr) {
            gActions.setFullScreen(!gConfig.fullScreen);
        }
        Changed();
        break;
    case kCrt:
        Flip(gConfig.showCrtFilter);
        break;
    case kCurve:
        Flip(gConfig.crtCurve);
        break;
    case kScanlines:
        Flip(gConfig.crtScanlines);
        break;
    case kBlur:
        Flip(gConfig.crtBlur);
        break;
    case kVignette:
        Flip(gConfig.crtVignette);
        break;
    case kSound:
        if (gActions.setSound != nullptr) {
            gActions.setSound(!gConfig.sound);
        }
        Changed();
        break;
    case kPad1:
    case kPad2:
        StepPad(row == kPad1 ? 0 : 1, delta == 0 ? 1 : delta);
        break;
    case kResetTop:
        if (delta == 0) {
            if (gActions.resetTop != nullptr) {
                gActions.resetTop();
            }
            gMessage = "TOP SCORE RESET";
            Changed();
        }
        break;
    default:
        break;
    }
}

void DoSave(int slot) {
    std::wstring error;
    if (gActions.save != nullptr && gActions.save(slot, error)) {
        gMessage = slot == 0 ? "SAVED TO THE QUICK SLOT" : "SAVED TO SLOT " + std::to_string(slot);
    } else {
        gMessage = Fit(Upper(error.empty() ? L"Could not save." : error), 36);
    }
}

void DoLoad(int slot) {
    std::wstring error;
    if (gActions.load == nullptr || !gActions.load(slot, error)) {
        gMessage = Fit(Upper(error.empty() ? L"Could not load." : error), 36);
    }
}

void Choose() {
    const std::vector<Row> rows = Rows();
    if (gCursor < 0 || gCursor >= static_cast<int>(rows.size()) || !rows[static_cast<size_t>(gCursor)].enabled) {
        return;
    }
    switch (gPage) {
    case Page::Main:
        gMainCursor = gCursor;
        switch (gCursor) {
        case 0:
            if (gActions.close != nullptr) {
                gActions.close();
            }
            break;
        case 1:
            Go(Page::Save, 0);
            break;
        case 2:
            Go(Page::Load, 0);
            break;
        case 3:
            Go(Page::Settings, 0);
            break;
        case 4:
            AskFirst(Ask::Restart, 0);
            break;
        case 5:
            AskFirst(Ask::Exit, 0);
            break;
        default:
            break;
        }
        break;
    case Page::Save:
        if (gCursor == kSlotRows - 1) {
            Go(Page::Main, gMainCursor);
        } else if (gCursor > 0 && SlotUsed(gCursor)) {
            // The quick save never asks, as with F6.
            AskFirst(Ask::Replace, gCursor);
        } else {
            DoSave(gCursor);
        }
        break;
    case Page::Load:
        if (gCursor == kSlotRows - 1) {
            Go(Page::Main, gMainCursor);
        } else {
            DoLoad(gCursor);
        }
        break;
    case Page::Settings:
        if (gCursor == kSettingsBack) {
            Go(Page::Main, gMainCursor);
        } else {
            gSettingsCursor = gCursor;
            ChangeSetting(gCursor, 0);
            SettleCursor();
        }
        break;
    case Page::Confirm: {
        const bool yes = gCursor == 1;
        const Ask ask = gAsk;
        if (!yes) {
            Go(gAskFrom, gAskFrom == Page::Main ? gMainCursor : gSlotCursor);
            break;
        }
        if (ask == Ask::Replace) {
            Go(Page::Save, gSlotCursor);
            DoSave(gAskSlot);
        } else if (ask == Ask::Restart) {
            if (gActions.restart != nullptr) {
                gActions.restart();
            }
        } else if (gActions.exit != nullptr) {
            gActions.exit();
        }
        break;
    }
    }
}

void Back() {
    switch (gPage) {
    case Page::Main:
        if (gActions.close != nullptr) {
            gActions.close();
        }
        break;
    case Page::Confirm:
        Go(gAskFrom, gAskFrom == Page::Main ? gMainCursor : gSlotCursor);
        break;
    default:
        Go(Page::Main, gMainCursor);
        break;
    }
}

const char* Heading() {
    switch (gPage) {
    case Page::Main:
        return "MENU";
    case Page::Save:
        return "SAVE GAME";
    case Page::Load:
        return "LOAD GAME";
    case Page::Settings:
        return "SETTINGS";
    case Page::Confirm:
        return "ARE YOU SURE?";
    }
    return "";
}

std::string Question() {
    switch (gAsk) {
    case Ask::Restart:
        return "RESTART THE GAME";
    case Ask::Exit:
        return "EXIT THE GAME";
    case Ask::Replace:
        return "REPLACE SLOT " + std::to_string(gAskSlot);
    }
    return "";
}

// Text centred in a panel, in columns of 8 pixels.
int Centre(int left, int width, size_t chars) {
    return left + (width - static_cast<int>(chars) * 8) / 2;
}

// The tumbler's two digits, rolling from gRollFrom to the current value.
void DrawTumbler(int x, int y, MenuInk ink) {
    const int value = ClampedStartRoom();
    ULONGLONG age = GetTickCount64() - gRollStart;
    if (gRollTestMs >= 0) {
        age = static_cast<ULONGLONG>(gRollTestMs);
    }
    const std::string now = Two(value);
    if (gRollDir == 0 || age >= kRollMs) {
        DrawMenuText(x, y, now.c_str(), ink);
        return;
    }
    const std::string old = Two(gRollFrom);
    // 0 at the start of the roll, 8 when the new digit sits in place.
    const int shift = static_cast<int>(age * 8 / kRollMs);
    for (int i = 0; i < 2; ++i) {
        const char newDigit[2] = {now[static_cast<size_t>(i)], 0};
        const char oldDigit[2] = {old[static_cast<size_t>(i)], 0};
        const int dx = x + i * 8;
        if (newDigit[0] == oldDigit[0]) {
            DrawMenuText(dx, y, newDigit, ink);
            continue;
        }
        // Up: the old digit leaves through the top and the new one comes
        // in from below. Down is the other way.
        const int outY = gRollDir > 0 ? y - shift : y + shift;
        const int inY = gRollDir > 0 ? y + 8 - shift : y - 8 + shift;
        DrawMenuText(dx, outY, oldDigit, ink, y, y + 8);
        DrawMenuText(dx, inY, newDigit, ink, y, y + 8);
    }
}

}  // namespace

void SetGameMenuActions(const GameMenuActions& actions) {
    gActions = actions;
}

bool GameMenuOpen() {
    return gOpen;
}

void ShowGameMenu() {
    gOpen = true;
    gMainCursor = 0;
    gRollDir = 0;
    gRollTestMs = -1;
    gHeldDir = -1;
    // A button already down when the menu opens is not a press.
    gPrevFire = true;
    gPrevBack = true;
    Go(Page::Main, 0);
}

void HideGameMenu() {
    gOpen = false;
}

void GameMenuPress(MenuMove move) {
    if (!gOpen) {
        return;
    }
    const std::vector<Row> rows = Rows();
    switch (move) {
    case MenuMove::Up:
        gCursor = NextEnabled(rows, gCursor, -1);
        break;
    case MenuMove::Down:
        gCursor = NextEnabled(rows, gCursor, 1);
        break;
    case MenuMove::Left:
    case MenuMove::Right: {
        const int delta = move == MenuMove::Left ? -1 : 1;
        if (gPage == Page::Settings && gCursor != kResetTop && gCursor != kSettingsBack &&
            gCursor < static_cast<int>(rows.size()) && rows[static_cast<size_t>(gCursor)].enabled) {
            ChangeSetting(gCursor, delta);
            SettleCursor();
        } else if (gPage == Page::Confirm) {
            gCursor = gCursor == 0 ? 1 : 0;
        }
        break;
    }
    case MenuMove::Choose:
        Choose();
        break;
    case MenuMove::Back:
        Back();
        break;
    }
}

void GameMenuPads(const PadInput& pad1, const PadInput& pad2) {
    if (!gOpen) {
        gPrevFire = true;
        gPrevBack = true;
        gHeldDir = -1;
        return;
    }
    const bool fire = pad1.fire || pad2.fire;
    const bool back = pad1.b || pad2.b;
    int dir = -1;
    if (pad1.up || pad2.up) {
        dir = static_cast<int>(MenuMove::Up);
    } else if (pad1.down || pad2.down) {
        dir = static_cast<int>(MenuMove::Down);
    } else if (pad1.left || pad2.left) {
        dir = static_cast<int>(MenuMove::Left);
    } else if (pad1.right || pad2.right) {
        dir = static_cast<int>(MenuMove::Right);
    }
    const ULONGLONG now = GetTickCount64();
    if (dir != gHeldDir) {
        gHeldDir = dir;
        gHeldSince = now;
        gLastRepeat = now;
        if (dir >= 0) {
            GameMenuPress(static_cast<MenuMove>(dir));
        }
    } else if (dir >= 0 && now - gHeldSince >= kRepeatDelayMs && now - gLastRepeat >= kRepeatMs) {
        gLastRepeat = now;
        GameMenuPress(static_cast<MenuMove>(dir));
    }
    if (fire && !gPrevFire) {
        gPrevFire = true;
        GameMenuPress(MenuMove::Choose);
    }
    if (back && !gPrevBack && gOpen) {
        gPrevBack = true;
        GameMenuPress(MenuMove::Back);
    }
    gPrevFire = fire;
    gPrevBack = back;
}

void DrawGameMenu() {
    if (!gOpen) {
        return;
    }
    const std::vector<Row> rows = Rows();
    const int n = static_cast<int>(rows.size());
    // Panel size in pixels, and the row step.
    int width = 0;
    int step = 12;
    int valueCols = 0;
    switch (gPage) {
    case Page::Main:
        width = 18 * 8;
        break;
    case Page::Confirm:
        width = 22 * 8;
        break;
    case Page::Save:
    case Page::Load:
        width = 38 * 8;
        step = 11;
        break;
    case Page::Settings:
        width = 38 * 8;
        step = 10;
        valueCols = 12;
        break;
    }
    const bool message = gPage == Page::Save || gPage == Page::Load || gPage == Page::Settings;
    const bool question = gPage == Page::Confirm;
    // 8 above the heading, the heading, 8 below it, an optional question
    // line, the rows, an optional message line, 6 at the bottom.
    int height = 8 + 8 + 8 + n * step + 6;
    if (question) {
        height += 14;
    }
    if (message) {
        height += 12;
    }
    const int left = (kWidth - width) / 2;
    int top = (kHeight - height) / 2;
    if (top < 0) {
        top = 0;
    }
    DrawMenuPanel(left, top, left + width, top + height);
    const char* heading = Heading();
    DrawMenuText(Centre(left, width, std::string(heading).size()), top + 8, heading, MenuInk::Yellow);
    int y = top + 24;
    if (question) {
        const std::string q = Question();
        DrawMenuText(Centre(left, width, q.size()), y, q.c_str(), MenuInk::Normal);
        y += 14;
    }
    // A lit row is a bar of inverse glyphs across the panel, two columns in
    // from each edge, so the cursor reads like the options page highlight.
    const int barCols = width / 8 - 2;
    const int barX = left + 8;
    for (int i = 0; i < n; ++i) {
        const Row& row = rows[static_cast<size_t>(i)];
        const bool lit = i == gCursor && row.enabled;
        const MenuInk ink = lit ? MenuInk::Lit : row.enabled ? MenuInk::Normal : MenuInk::Grey;
        std::string line(static_cast<size_t>(barCols), ' ');
        std::string label = " " + row.label;
        const bool centred = gPage == Page::Main || gPage == Page::Confirm;
        if (centred) {
            label = row.label;
            const size_t pad = (static_cast<size_t>(barCols) - label.size()) / 2;
            line.replace(pad, label.size(), label);
        } else {
            line.replace(0, std::min(label.size(), line.size()), Fit(label, line.size()));
        }
        std::string value;
        size_t valueAt = 0;
        if (!row.value.empty() && valueCols > 0) {
            value = row.arrows ? "< " + row.value + " >" : row.value;
            valueAt = static_cast<size_t>(barCols) - 1 - value.size();
            line.replace(valueAt, value.size(), value);
        }
        DrawMenuText(barX, y, line.c_str(), ink);
        // The START ROOM digits are drawn again, rolling.
        if (gPage == Page::Settings && i == kStartRoom) {
            DrawTumbler(barX + static_cast<int>(valueAt + 2) * 8, y, ink);
        }
        y += step;
    }
    if (message && !gMessage.empty()) {
        const std::string text = Fit(gMessage, static_cast<size_t>(barCols));
        DrawMenuText(Centre(left, width, text.size()), y + 4, text.c_str(), MenuInk::Yellow);
    }
}

bool GameMenuShowForTest(const std::string& page, int row, int rollMs) {
    ShowGameMenu();
    if (page == "main") {
        Go(Page::Main, row);
    } else if (page == "save") {
        Go(Page::Save, row);
        gMessage = "SAVED TO SLOT 3";
    } else if (page == "load") {
        Go(Page::Load, row);
    } else if (page == "settings") {
        Go(Page::Settings, row);
        if (rollMs > 0) {
            gRollFrom = ClampedStartRoom() > 0 ? ClampedStartRoom() - 1 : 0;
            gRollDir = 1;
            gRollTestMs = rollMs;
        }
    } else if (page == "confirm") {
        gAsk = Ask::Restart;
        gAskFrom = Page::Main;
        Go(Page::Confirm, row);
    } else {
        return false;
    }
    gCursor = row;
    SettleCursor();
    return true;
}

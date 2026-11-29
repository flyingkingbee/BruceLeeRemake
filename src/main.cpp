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
#include <timeapi.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <d2d1.h>
#include <d2d1helper.h>

#include "bruce.h"
#include "config.h"
#include "crt.h"
#include "draw.h"
#include "fighter.h"
#include "front.h"
#include "game.h"
#include "load.h"
#include "pad.h"
#include "collision.h"
#include "room.h"
#include "savegame.h"
#include "sound.h"
#include "gamemenu.h"
#include "ui.h"

#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <fstream>
#include <new>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

#pragma comment(lib, "d2d1.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "winmm.lib")

#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002
#endif

bool gHumanOpponent = false;  // $42CA. F5. Clear is COMPUTER.
bool gOpponentYielded = false;
bool gTwoPlayers = false;     // $42C9. F3. Clear is 1 PLAYER.

namespace {

constexpr D2D1_COLOR_F kBorderF{0.f, 0.f, 0.f, 1.f};

ID2D1Factory* gFactory = nullptr;
ID2D1HwndRenderTarget* gTarget = nullptr;
ID2D1Bitmap* gBitmap = nullptr;
// The filtered picture is already at window size, so this bitmap changes
// when the fitted rectangle does.
ID2D1Bitmap* gCrtBitmap = nullptr;
std::vector<uint32_t> gCrtPixels;
UINT gCrtWidth = 0;
UINT gCrtHeight = 0;

// Title picture, then the options page, then between_rooms, then play.
// GameOver is $188E, after the last fall.
enum class Stage { Title, Menu, Player, Play, GameOver };
Stage gStage = Stage::Play;
bool gTitleStart = false;
bool gMenuStart = false;
bool gPrevF3 = false;
bool gPrevF5 = false;
// $49/$4A on the options page. open_room and every option key store $0960,
// 2400 screens, and game_over_raster counts it down once a screen. This
// loop is three screens a pass, so 800 passes. At 0 title_loop jumps to
// attract_demo. Near $0800 it prints string $0E, the spaces
// that wipe the handedness line: 351 screens, 117 passes, after the key.
constexpr int kMenuTimeout = 800;
constexpr int kHandWipe = 117;
int gMenuIdle = 0;
// The handedness string print_string left on row 10, or none.
const char* gHandLine = nullptr;
// $42CB and $42CC. attract_demo keeps the two options there and clears
// $42C9 and $42CA, so the demo is one player against the computer. The
// next options page copies them back.
bool gSavedTwoPlayers = false;
bool gSavedHumanOpponent = false;
// One fresh key on the options page: title_key ($0956) and menu_key
// ($08D2). Shift with F3 or F5 is the same key, since menu_key drops bit 7.
// L and R set joystick 1, Shift-L and Shift-R joystick 2. Strings $08,
// $09, $0A, and $0D go on row 10, and menu_settle puts the timeout back.
// The live page and the trace option Keys= both come through here.
enum class MenuKey { F3, F5, L, R };
void PressMenuKey(MenuKey key, bool shift) {
    if (key == MenuKey::F3) {
        gTwoPlayers = !gTwoPlayers;
    } else if (key == MenuKey::F5) {
        gHumanOpponent = !gHumanOpponent;
    } else {
        const bool left = key == MenuKey::L;
        SetLeftHanded(shift ? 1 : 0, left);
        if (shift) {
            gHandLine = left ? "JOYSTICK # 2 IS IN LEFT HANDED MODE " : "JOYSTICK # 2 IS IN RIGHT HANDED MODE";
        } else {
            gHandLine = left ? "JOYSTICK # 1 IS IN LEFT HANDED MODE " : "JOYSTICK # 1 IS IN RIGHT HANDED MODE";
        }
    }
    gMenuIdle = 0;
    ComposeMenu(gTwoPlayers, gHumanOpponent, gHandLine);
}
// Joystick 1's button went down during the demo. wait_button_up holds the
// demo until it is up, and then start runs.
bool gDemoExit = false;
// between_rooms counts $48 from $40, or $80 when two players are selected.
// This loop sleeps three PAL frames. 21 passes is 63 of the 64. 43 is 129
// of the 128.
int gPlayerFrames = 0;
// A fall, rather than the opening page. The countdown then returns to the
// room instead of starting a new game.
bool gAfterFall = false;
// game_over waits $FE raster counts, then either between_lives or $40 more.
// 254 PAL frames is 85 passes of this three-frame sleep (255). The extra
// $40 is 21 passes (63). Together they are the 106 used when nobody is left.
constexpr int kGameOverLong = 85;
constexpr int kGameOverShort = 21;
int gGameOverFrames = 0;
// Set once the $FE wait has finished and the partner is already out.
bool gGameOverTail = false;
// TimingLog=<file> is the timing test, tests/run_timing.py. The game runs
// as usual for TimingTicks Ticks (500 by default), writes one line per Tick
// with the time since the last Tick's paint started and the time this paint
// took, both in ms, and closes without saving the settings. TimingPaintMs
// adds that many ms of busy work to each paint, standing in for a slow PC.
struct TimingRun {
    bool on = false;
    std::wstring path;
    int ticks = 500;
    double paintLoadMs = 0.0;
    LARGE_INTEGER freq{};
    LONGLONG last = 0;
    std::vector<double> period;
    std::vector<double> paint;
};
TimingRun gTiming;
// Space during play, the gamepad menu button, or another program taking
// the keyboard. Settings is this program, so it does not pause the game.
// A click on the picture, Space, or the menu button clears the pause.
// Focus coming back does not: the picture stays covered until one of those.
bool gPaused = false;
// ShowWindow activates the window before the loop. Ignore that, and any
// activate that arrives while the window is still being created.
bool gRunLoop = false;
// The click that resumes also completes a double-click. That second half
// must not flip full screen.
bool gPauseClick = false;
// The menu button is an edge. Armed once the picture has the keyboard, so
// a button already held when focus returns does not resume on its own.
bool gMenuArmed = false;
bool gPrevMenu = false;
// The View button opens Settings, and closes it on the next press. Armed
// while this program is in front, including while Settings itself is.
bool gViewArmed = false;
bool gPrevView = false;
// $1385. Nonzero skips the options tune. clear_work_ram does not touch it,
// so F1 and a new game keep the choice made with S.
bool gSkipOptionsTune = false;
// $09BB. open_room decrements it once. Below zero, the tune starts and the
// byte reloads with 4. S and clear_work_ram store 0, so the next options
// page that is allowed to play starts the tune at once.
uint8_t gOptionsTuneHold = 0;
// This visit called start_tune. Turning sound on again restarts that tune.
bool gOptionsTunePlaying = false;
// After the in-game menu closes, the button that closed it may still be
// down. The game waits for it to come up, so A on RESUME is not a punch.
bool gMenuRelease = false;

bool WindowHasKeyboardFocus(HWND hwnd) {
    // The foreground window owns the keyboard. A menu can clear GetFocus
    // without giving the keys to another window, so this follows the
    // foreground window rather than GetFocus.
    return hwnd != nullptr && !IsIconic(hwnd) && GetForegroundWindow() == hwnd;
}

bool ApplicationHasKeyboardFocus() {
    const HWND fg = GetForegroundWindow();
    if (fg == nullptr) {
        return false;
    }
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}

// pause_lockout. Logic frames of the pause before fire_resumes reads the
// button.
int gPauseLockout = 0;
// A load reads the pause into these. LoadFromSlot sets the pause itself
// after the stage has changed, without SetPaused's caption reset.
bool gLoadedPaused = false;
int gLoadedLockout = 0;

void SetPaused(bool on) {
    if (gPaused == on) {
        return;
    }
    gPaused = on;
    SetAudioPaused(on);
    // $06 in bits 1-2 of $0105: three frames before the button can resume.
    gPauseLockout = 3;
    // $1A22. Leaving the pause puts back band colors the idle pause cycled.
    if (!on && EndIdlePause() && gStage == Stage::Play) {
        Compose();
    }
    // $1A42. Space and the idle timeout enter the $0105 pause by storing
    // $11 and calling timed_caption, so the word is up, and the following
    // frames skip the countdown. The picture is already composed for this
    // frame, so it is drawn again with the word showing.
    if (on && gStage == Stage::Play) {
        ResetPlayerCaption();
        Compose();
    }
}

void ReleaseTarget() {
    if (gCrtBitmap) {
        gCrtBitmap->Release();
        gCrtBitmap = nullptr;
    }
    ForgetCrtPicture();
    gCrtWidth = 0;
    gCrtHeight = 0;
    if (gBitmap) {
        gBitmap->Release();
        gBitmap = nullptr;
    }
    if (gTarget) {
        gTarget->Release();
        gTarget = nullptr;
    }
}

bool EnsureCrtBitmap(UINT width, UINT height) {
    if (gCrtBitmap != nullptr && gCrtWidth == width && gCrtHeight == height) {
        return true;
    }
    if (gCrtBitmap != nullptr) {
        gCrtBitmap->Release();
        gCrtBitmap = nullptr;
    }
    gCrtWidth = 0;
    gCrtHeight = 0;
    gCrtPixels.resize(static_cast<size_t>(width) * height);
    const HRESULT hr = gTarget->CreateBitmap(
        D2D1::SizeU(width, height),
        nullptr,
        width * static_cast<UINT32>(sizeof(uint32_t)),
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
        &gCrtBitmap);
    if (FAILED(hr) || gCrtBitmap == nullptr) {
        gCrtBitmap = nullptr;
        return false;
    }
    gCrtWidth = width;
    gCrtHeight = height;
    // A new bitmap holds nothing yet, so the next picture is shaded and
    // uploaded whole.
    ForgetCrtPicture();
    return true;
}

void CoverPause() {
    if (!gPaused) {
        return;
    }
    DrawPausedBanner();
}

void RestorePause(const std::vector<uint32_t>& under) {
    if (under.empty()) {
        return;
    }
    for (int y = 0; y < kPausedBandHeight; ++y) {
        uint32_t* dst = g.pixels.data() + static_cast<size_t>(kPausedBandTop + y) * kWidth;
        const uint32_t* src = under.data() + static_cast<size_t>(y) * kWidth;
        std::memcpy(dst, src, kWidth * sizeof(uint32_t));
    }
}

bool gFlash = false;
ULONGLONG gFlashStart = 0;
// "saved to slot 3" and the like stay in the title bar until this tick.
// 0 shows the usual title.
ULONGLONG gTitleNoteUntil = 0;
constexpr ULONGLONG kTitleNoteMs = 2000;

std::vector<uint32_t> CoverFlash() {
    std::vector<uint32_t> under;
    if (!gFlash || g.pixels.size() < static_cast<size_t>(kWidth) * kHeight) {
        return under;
    }
    const int age = static_cast<int>(GetTickCount64() - gFlashStart);
    if (age < 0 || age >= kCameraFlashMs) {
        gFlash = false;
        return under;
    }
    under.resize(static_cast<size_t>(kCameraFlashW) * kCameraFlashH);
    for (int y = 0; y < kCameraFlashH; ++y) {
        const uint32_t* src = g.pixels.data() + static_cast<size_t>(kCameraFlashY + y) * kWidth + kCameraFlashX;
        std::memcpy(under.data() + static_cast<size_t>(y) * kCameraFlashW, src,
                    kCameraFlashW * sizeof(uint32_t));
    }
    DrawCameraFlash(age);
    return under;
}

void RestoreFlash(const std::vector<uint32_t>& under) {
    if (under.size() != static_cast<size_t>(kCameraFlashW) * kCameraFlashH) {
        return;
    }
    if (g.pixels.size() < static_cast<size_t>(kWidth) * kHeight) {
        return;
    }
    for (int y = 0; y < kCameraFlashH; ++y) {
        uint32_t* dst = g.pixels.data() + static_cast<size_t>(kCameraFlashY + y) * kWidth + kCameraFlashX;
        std::memcpy(dst, under.data() + static_cast<size_t>(y) * kCameraFlashW,
                    kCameraFlashW * sizeof(uint32_t));
    }
}

void StartFlash() {
    gFlash = true;
    gFlashStart = GetTickCount64();
}

std::vector<uint32_t> SavePauseBand() {
    std::vector<uint32_t> under(static_cast<size_t>(kPausedBandHeight) * kWidth);
    for (int y = 0; y < kPausedBandHeight; ++y) {
        const uint32_t* src = g.pixels.data() + static_cast<size_t>(kPausedBandTop + y) * kWidth;
        std::memcpy(under.data() + static_cast<size_t>(y) * kWidth, src, kWidth * sizeof(uint32_t));
    }
    return under;
}

template <class T>
struct ComPtr {
    T* p = nullptr;
    ComPtr() = default;
    ComPtr(const ComPtr&) = delete;
    ComPtr& operator=(const ComPtr&) = delete;
    ~ComPtr() {
        if (p) {
            p->Release();
        }
    }
    T* Get() const { return p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p != nullptr; }
    void Reset() {
        if (p) {
            p->Release();
            p = nullptr;
        }
    }
    // Empty slot for an out-parameter. The caller has not stored a pointer yet.
    T** Receive() { return &p; }
};

// CoInitialize on this thread, released after the COM pointers that use it.
struct ComApartment {
    bool balance = false;
    ComApartment() {
        const HRESULT co = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        balance = co == S_OK || co == S_FALSE;
    }
    ComApartment(const ComApartment&) = delete;
    ComApartment& operator=(const ComApartment&) = delete;
    ~ComApartment() {
        if (balance) {
            CoUninitialize();
        }
    }
};

// Where the 320 by 200 picture sits in the window. The CRT resample is 1:1
// in that same rectangle. A filter with every part off keeps the sharp scale.
struct FramePlace {
    D2D1_RECT_F sharp{};
    D2D1_RECT_F crtDest{};
    UINT crtW = 0;
    UINT crtH = 0;
    bool crt = false;
    CrtOptions options{};
};

FramePlace PlaceFrame(float cw, float ch) {
    FramePlace place;
    place.options = CrtOptions{gConfig.crtCurve, gConfig.crtScanlines, gConfig.crtBlur, gConfig.crtVignette};
    const float scale = (cw / kWidth < ch / kHeight) ? cw / kWidth : ch / kHeight;
    const float dw = kWidth * scale;
    const float dh = kHeight * scale;
    place.sharp = D2D1::RectF((cw - dw) * 0.5f, (ch - dh) * 0.5f,
                              (cw - dw) * 0.5f + dw, (ch - dh) * 0.5f + dh);
    const bool crtParts = place.options.curve || place.options.scanlines || place.options.blur || place.options.vignette;
    // ShowCRTFilter resamples into the same fitted rectangle. The samples are
    // already window pixels, so the blit is 1:1. Off, and a filter with every
    // part turned off, keeps the nearest-neighbor scale of the 320 by 200 picture.
    if (gConfig.showCrtFilter && crtParts && dw >= 1.f && dh >= 1.f) {
        place.crtW = static_cast<UINT>(dw);
        place.crtH = static_cast<UINT>(dh);
        const float ox = std::floor((cw - static_cast<float>(place.crtW)) * 0.5f);
        const float oy = std::floor((ch - static_cast<float>(place.crtH)) * 0.5f);
        place.crtDest = D2D1::RectF(ox, oy, ox + static_cast<float>(place.crtW), oy + static_cast<float>(place.crtH));
        place.crt = true;
    }
    return place;
}

HRESULT DrawPlaced(ID2D1RenderTarget* target, ID2D1Bitmap* bitmap, const D2D1_RECT_F& dest) {
    target->BeginDraw();
    target->Clear(kBorderF);
    target->DrawBitmap(bitmap, dest, 1.f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    return target->EndDraw();
}

bool EnsureTarget(HWND hwnd) {
    if (gTarget) {
        return true;
    }
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const UINT w = static_cast<UINT>(rc.right - rc.left);
    const UINT h = static_cast<UINT>(rc.bottom - rc.top);
    const HRESULT hr = gFactory->CreateHwndRenderTarget(
        D2D1::RenderTargetProperties(),
        D2D1::HwndRenderTargetProperties(hwnd, D2D1::SizeU(w, h)),
        &gTarget);
    if (FAILED(hr)) {
        return false;
    }
    gTarget->CreateBitmap(
        D2D1::SizeU(kWidth, kHeight),
        g.pixels.data(),
        kWidth * sizeof(uint32_t),
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE)),
        &gBitmap);
    return gBitmap != nullptr;
}

void Paint(HWND hwnd) {
    if (!EnsureTarget(hwnd)) {
        return;
    }
    // The band is painted into g.pixels for this blit, then put back, so a
    // later logic frame still has the picture that was under the letters.
    // The in-game menu is drawn the same way, over the whole picture, and
    // covers the band when the game under it is paused.
    std::vector<uint32_t> underPause;
    std::vector<uint32_t> underMenu;
    if (GameMenuOpen()) {
        underMenu = g.pixels;
        DrawGameMenu();
    } else if (gPaused) {
        underPause = SavePauseBand();
        CoverPause();
    }
    // Same as the pause band: in the picture for this blit, then put back.
    const std::vector<uint32_t> underFlash = CoverFlash();
    const D2D1_SIZE_F size = gTarget->GetSize();
    const FramePlace place = PlaceFrame(size.width, size.height);
    bool crt = false;
    if (place.crt && EnsureCrtBitmap(place.crtW, place.crtH)) {
        // Most of the picture stays put from one frame to the next, so only
        // the parts whose source pixels changed are shaded and uploaded.
        const UINT32 pitch = place.crtW * static_cast<UINT32>(sizeof(uint32_t));
        const std::vector<CrtRect>& changed = ApplyCrtChanged(
            g.pixels.data(), kWidth, kHeight, gCrtPixels.data(),
            static_cast<int>(place.crtW), static_cast<int>(place.crtH), place.options);
        for (const CrtRect& r : changed) {
            const D2D1_RECT_U rect = D2D1::RectU(static_cast<UINT32>(r.left), static_cast<UINT32>(r.top),
                                                 static_cast<UINT32>(r.right), static_cast<UINT32>(r.bottom));
            const uint32_t* first = gCrtPixels.data() + static_cast<size_t>(r.top) * place.crtW + static_cast<size_t>(r.left);
            gCrtBitmap->CopyFromMemory(&rect, first, pitch);
        }
        crt = true;
    }
    if (!crt) {
        gBitmap->CopyFromMemory(nullptr, g.pixels.data(), kWidth * sizeof(uint32_t));
    }
    const HRESULT hr = DrawPlaced(gTarget, crt ? gCrtBitmap : gBitmap, crt ? place.crtDest : place.sharp);
    RestoreFlash(underFlash);
    RestorePause(underPause);
    if (!underMenu.empty()) {
        g.pixels.swap(underMenu);
    }
    if (hr == D2DERR_RECREATE_TARGET) {
        ReleaseTarget();
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

bool EncodePng(IWICImagingFactory* factory, IWICBitmap* bitmap, std::vector<uint8_t>& png) {
    ComPtr<IStream> stream;
    if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, stream.Receive()))) {
        return false;
    }
    ComPtr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.Receive()))) {
        return false;
    }
    if (FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache))) {
        return false;
    }
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(frame.Receive(), nullptr))) {
        return false;
    }
    if (FAILED(frame->Initialize(nullptr)) || FAILED(frame->WriteSource(bitmap, nullptr)) ||
        FAILED(frame->Commit()) || FAILED(encoder->Commit())) {
        return false;
    }
    STATSTG stat{};
    if (FAILED(stream->Stat(&stat, STATFLAG_NONAME))) {
        return false;
    }
    if (stat.cbSize.QuadPart < 8 || stat.cbSize.QuadPart > 64ull * 1024ull * 1024ull) {
        return false;
    }
    const ULONG n = static_cast<ULONG>(stat.cbSize.QuadPart);
    const LARGE_INTEGER zero{};
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) {
        return false;
    }
    png.resize(n);
    ULONG read = 0;
    return SUCCEEDED(stream->Read(png.data(), n, &read)) && read == n;
}

// Same draw as Paint, into a bitmap the size of the render target. The menu
// bar is outside that target, so it is not in the picture.
bool RenderWindowPng(std::vector<uint8_t>& png) {
    const D2D1_SIZE_U pixel = gTarget->GetPixelSize();
    if (pixel.width == 0 || pixel.height == 0 || pixel.width > 16384 || pixel.height > 16384) {
        return false;
    }
    float dpiX = 96.f;
    float dpiY = 96.f;
    gTarget->GetDpi(&dpiX, &dpiY);
    if (dpiX < 1.f) {
        dpiX = 96.f;
    }
    if (dpiY < 1.f) {
        dpiY = 96.f;
    }
    const D2D1_SIZE_F size = gTarget->GetSize();
    const FramePlace place = PlaceFrame(size.width, size.height);
    bool ok = false;
    {
        // Declared first so its destructor runs after the COM pointers.
        ComApartment apartment;
        ComPtr<IWICImagingFactory> factory;
        if (SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                       IID_PPV_ARGS(factory.Receive())))) {
            ComPtr<IWICBitmap> wic;
            if (SUCCEEDED(factory->CreateBitmap(pixel.width, pixel.height, GUID_WICPixelFormat32bppBGR,
                                                WICBitmapCacheOnDemand, wic.Receive()))) {
                const D2D1_RENDER_TARGET_PROPERTIES props = D2D1::RenderTargetProperties(
                    D2D1_RENDER_TARGET_TYPE_DEFAULT,
                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE),
                    dpiX, dpiY);
                ComPtr<ID2D1Bitmap> picture;
                bool drew = false;
                {
                    ComPtr<ID2D1RenderTarget> shot;
                    if (SUCCEEDED(gFactory->CreateWicBitmapRenderTarget(wic.Get(), props, shot.Receive()))) {
                        shot->SetDpi(dpiX, dpiY);
                        const D2D1_BITMAP_PROPERTIES bitmapProps = D2D1::BitmapProperties(
                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_IGNORE), dpiX, dpiY);
                        const uint64_t crtCount = static_cast<uint64_t>(place.crtW) * place.crtH;
                        const bool drawCrt = place.crt && crtCount > 0 && crtCount <= 16384ull * 16384ull;
                        if (drawCrt) {
                            std::vector<uint32_t> crtPixels(static_cast<size_t>(crtCount));
                            ApplyCrt(g.pixels.data(), kWidth, kHeight, crtPixels.data(),
                                     static_cast<int>(place.crtW), static_cast<int>(place.crtH), place.options);
                            if (SUCCEEDED(shot->CreateBitmap(D2D1::SizeU(place.crtW, place.crtH), crtPixels.data(),
                                                             place.crtW * static_cast<UINT32>(sizeof(uint32_t)),
                                                             bitmapProps, picture.Receive())) &&
                                SUCCEEDED(DrawPlaced(shot.Get(), picture.Get(), place.crtDest))) {
                                drew = true;
                            }
                        }
                        if (!drew) {
                            picture.Reset();
                            if (SUCCEEDED(shot->CreateBitmap(D2D1::SizeU(kWidth, kHeight), g.pixels.data(),
                                                             kWidth * static_cast<UINT32>(sizeof(uint32_t)),
                                                             bitmapProps, picture.Receive())) &&
                                SUCCEEDED(DrawPlaced(shot.Get(), picture.Get(), place.sharp))) {
                                drew = true;
                            }
                        }
                    }
                }
                if (drew) {
                    ok = EncodePng(factory.Get(), wic.Get(), png);
                }
            }
        }
    }
    return ok;
}

// ScreenShot00.png through ScreenShot99.png. An existing file, of any kind,
// is left alone and the next number is tried.
bool WriteScreenshotFile(const std::vector<uint8_t>& png, std::wstring& error) {
    if (png.empty() || png.size() > 0xFFFFFFFFu) {
        error = L"Could not take a screenshot.";
        return false;
    }
    const std::wstring dir = PicturesDirectory();
    if (!MakeDirectory(dir)) {
        error = L"Could not create the folder " + dir;
        return false;
    }
    for (int n = 0; n < 100; ++n) {
        wchar_t name[32];
        swprintf_s(name, L"ScreenShot%02d.png", n);
        const std::wstring path = dir + L"\\" + name;
        const HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW,
                                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file == INVALID_HANDLE_VALUE) {
            if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                continue;
            }
            error = L"Could not write " + path;
            return false;
        }
        DWORD written = 0;
        const BOOL wrote = WriteFile(file, png.data(), static_cast<DWORD>(png.size()), &written, nullptr);
        CloseHandle(file);
        if (!wrote || written != png.size()) {
            error = L"Could not write " + path;
            return false;
        }
        return true;
    }
    error = L"ScreenShot00.png through ScreenShot99.png already exist in " + dir + L".";
    return false;
}

bool SaveScreenshot(HWND hwnd, std::wstring& error) {
    if (!EnsureTarget(hwnd) || g.pixels.size() < static_cast<size_t>(kWidth) * kHeight) {
        error = L"Could not take a screenshot.";
        return false;
    }
    std::vector<uint8_t> png;
    if (!RenderWindowPng(png)) {
        error = L"Could not take a screenshot.";
        return false;
    }
    return WriteScreenshotFile(png, error);
}

void TakeScreenshot(HWND hwnd) {
    // The band is in the picture the window is showing. Put it back before
    // this returns, including when the save fails, so the next frame is clean.
    std::vector<uint32_t> underPause;
    std::vector<uint32_t> underMenu;
    if (GameMenuOpen()) {
        underMenu = g.pixels;
        DrawGameMenu();
    } else if (gPaused) {
        underPause = SavePauseBand();
        CoverPause();
    }
    // A flash already on screen is part of this picture. The one for this
    // save starts after the file is written, so the file does not contain it.
    const std::vector<uint32_t> underFlash = CoverFlash();
    std::wstring error;
    bool ok = false;
    try {
        ok = SaveScreenshot(hwnd, error);
    } catch (const std::bad_alloc&) {
        error = L"Could not take a screenshot.";
    }
    RestoreFlash(underFlash);
    RestorePause(underPause);
    if (!underMenu.empty()) {
        g.pixels.swap(underMenu);
    }
    if (ok) {
        StartFlash();
        return;
    }
    if (error.empty()) {
        error = L"Could not take a screenshot.";
    }
    MessageBoxW(hwnd, error.c_str(), L"Bruce Lee Remake", MB_ICONERROR);
}

// Borderless, the size of one monitor. The display mode is left alone.
// FullScreen in config.ini chooses the start. A double-click switches.
// The maximize button turns it on.
bool gFullScreen = false;
WINDOWPLACEMENT gWindowedPlace{};
LONG gWindowedStyle = 0;
LONG gWindowedExStyle = 0;
HMENU gMenu = nullptr;
HWND gHwnd = nullptr;
std::vector<uint8_t> gTitle;
int gShownRoom = -1;

bool MonitorBounds(HWND hwnd, RECT& bounds) {
    const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{};
    info.cbSize = sizeof(info);
    if (!GetMonitorInfoW(monitor, &info)) {
        return false;
    }
    bounds = info.rcMonitor;
    return true;
}

void SetBorderlessFrame(HWND hwnd, bool borderless) {
    // Square corners and no caption edge, or the desktop shows in the corners.
    const DWM_WINDOW_CORNER_PREFERENCE corners = borderless ? DWMWCP_DONOTROUND : DWMWCP_DEFAULT;
    DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &corners, sizeof(corners));
    const COLORREF border = borderless ? DWMWA_COLOR_NONE : DWMWA_COLOR_DEFAULT;
    DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &border, sizeof(border));
}

void RefitFullScreen(HWND hwnd) {
    if (!gFullScreen) {
        return;
    }
    RECT bounds{};
    if (!MonitorBounds(hwnd, bounds)) {
        return;
    }
    SetWindowPos(hwnd, HWND_TOP,
                 bounds.left, bounds.top,
                 bounds.right - bounds.left,
                 bounds.bottom - bounds.top,
                 SWP_FRAMECHANGED | SWP_NOOWNERZORDER | SWP_NOCOPYBITS);
}

void SetFullScreen(HWND hwnd, bool full) {
    if (full == gFullScreen) {
        return;
    }
    if (full) {
        WINDOWPLACEMENT place{};
        place.length = static_cast<UINT>(sizeof(place));
        RECT bounds{};
        if (!GetWindowPlacement(hwnd, &place) || !MonitorBounds(hwnd, bounds)) {
            RefreshSettingsDialog();
            return;
        }
        // A window created hidden reports SW_HIDE. Putting that back would hide it.
        if (place.showCmd == SW_HIDE) {
            place.showCmd = SW_SHOWNORMAL;
        }
        gWindowedPlace = place;
        gWindowedStyle = GetWindowLongW(hwnd, GWL_STYLE);
        gWindowedExStyle = GetWindowLongW(hwnd, GWL_EXSTYLE);
        const LONG visible = gWindowedStyle & WS_VISIBLE;
        SetWindowLongW(hwnd, GWL_STYLE, WS_POPUP | visible);
        SetWindowLongW(hwnd, GWL_EXSTYLE,
                       gWindowedExStyle & ~(WS_EX_DLGMODALFRAME | WS_EX_WINDOWEDGE |
                                            WS_EX_CLIENTEDGE | WS_EX_STATICEDGE));
        gFullScreen = true;
        SetBorderlessFrame(hwnd, true);
        SetMenu(hwnd, nullptr);
        RefitFullScreen(hwnd);
    } else {
        gFullScreen = false;
        SetBorderlessFrame(hwnd, false);
        if (gMenu) {
            SetMenu(hwnd, gMenu);
        }
        const LONG visible = GetWindowLongW(hwnd, GWL_STYLE) & WS_VISIBLE;
        SetWindowLongW(hwnd, GWL_STYLE, gWindowedStyle | visible);
        SetWindowLongW(hwnd, GWL_EXSTYLE, gWindowedExStyle);
        SetWindowPlacement(hwnd, &gWindowedPlace);
        SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER |
                     SWP_NOOWNERZORDER | SWP_FRAMECHANGED | SWP_NOCOPYBITS);
        DrawMenuBar(hwnd);
        ApplyAppTheme(hwnd);
    }
    gConfig.fullScreen = gFullScreen;
    RefreshSettingsDialog();
    InvalidateRect(hwnd, nullptr, FALSE);
}

void RestartGame(HWND hwnd);
void OpenMenu(HWND hwnd);
void CloseMenu();
void EndDemo();
void ApplySoundSetting(HWND hwnd, bool on);

bool CanSave();
void EnterLoadedGame(SaveFile& file);
void SaveToSlot(HWND hwnd, int slot);
void LoadFromSlot(HWND hwnd, int slot);

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_INITMENUPOPUP:
        UpdateFileMenu(reinterpret_cast<HMENU>(wp), CanSave());
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_NCCALCSIZE:
        // Popup fullscreen has no caption. The client area is the whole window.
        if (gFullScreen && wp) {
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_SIZE:
        if (gTarget) {
            gTarget->Resize(D2D1::SizeU(LOWORD(lp), HIWORD(lp)));
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_DISPLAYCHANGE:
        RefitFullScreen(hwnd);
        return 0;
    case WM_NCPAINT: {
        const LRESULT result = DefWindowProcW(hwnd, msg, wp, lp);
        // lp is a region here, not the menu-bar draw struct.
        PaintDarkMenuBar(hwnd, 0);
        return result;
    }
    case 0x0091:  // WM_UAHDRAWMENU. The themed menu bar asks for its background here.
        if (PaintDarkMenuBar(hwnd, lp)) {
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_SETTINGCHANGE:
    case WM_SYSCOLORCHANGE:
    case WM_THEMECHANGED:
        ApplyAppTheme(hwnd);
        return 0;
    case WM_ACTIVATEAPP:
        // wParam is false when another program is taking the foreground.
        // Moving to Settings stays inside this process and does not pause.
        if (gRunLoop && gConfig.pauseOnFocusLoss && wp == FALSE) {
            SetPaused(true);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_LBUTTONDOWN:
        if (gPaused) {
            SetPaused(false);
            gPauseClick = true;
            return 0;
        }
        gPauseClick = false;
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_LBUTTONDBLCLK:
        if (gPauseClick) {
            gPauseClick = false;
            return 0;
        }
        SetFullScreen(hwnd, !gFullScreen);
        return 0;
    case WM_NCLBUTTONDOWN:
        // The picture click is WM_LBUTTONDOWN. The caption is part of the
        // window too. Close, minimize, and the menu bar keep the pause.
        if (gPaused && wp != HTCLOSE && wp != HTMINBUTTON && wp != HTMENU) {
            SetPaused(false);
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_NCLBUTTONDBLCLK:
        // Close and minimize keep their own clicks. Maximize enters fullscreen.
        if (wp == HTCLOSE || wp == HTMINBUTTON) {
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
        if (wp == HTMAXBUTTON) {
            SetFullScreen(hwnd, true);
            return 0;
        }
        SetFullScreen(hwnd, !gFullScreen);
        return 0;
    case WM_SYSCOMMAND:
        // The caption button, the system menu, and Win+Up all send this.
        // The low four bits are used by Windows and are not part of the command.
        if ((wp & 0xFFF0) == SC_MAXIMIZE) {
            SetFullScreen(hwnd, true);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        Paint(hwnd);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_RESTART:
            RestartGame(hwnd);
            return 0;
        case ID_SCREENSHOT:
            TakeScreenshot(hwnd);
            return 0;
        case ID_EXIT:
            DestroyWindow(hwnd);
            return 0;
        case ID_MANUAL:
            OpenManual(hwnd);
            return 0;
        case ID_ABOUT:
            ShowAbout(hwnd);
            return 0;
        case ID_KEYS:
            ShowKeyboardShortcuts(hwnd);
            return 0;
        case ID_CONTROLLER:
            ShowControllerMapping(hwnd);
            return 0;
        case ID_SETTINGS:
            ToggleSettings(hwnd);
            return 0;
        case ID_SAVE:
        case ID_LOAD:
            // Left Ctrl is player 2's button and S is player 2's down. With
            // player 2 on the keyboard, that pair is a move, not Ctrl+S.
            if (gStage == Stage::Play && (gTwoPlayers || gHumanOpponent) && GetKeyState(VK_LCONTROL) < 0) {
                return 0;
            }
            ShowSlotMenu(hwnd, LOWORD(wp) == ID_SAVE, CanSave());
            return 0;
        case ID_QUICKSAVE:
            SaveToSlot(hwnd, 0);
            return 0;
        case ID_QUICKLOAD:
            LoadFromSlot(hwnd, 0);
            return 0;
        default:
            if (LOWORD(wp) >= ID_SAVE_SLOT_FIRST && LOWORD(wp) <= ID_SAVE_SLOT_LAST) {
                SaveToSlot(hwnd, LOWORD(wp) - ID_SAVE_SLOT_FIRST + 1);
                return 0;
            }
            if (LOWORD(wp) >= ID_LOAD_SLOT_FIRST && LOWORD(wp) <= ID_LOAD_SLOT_LAST) {
                LoadFromSlot(hwnd, LOWORD(wp) - ID_LOAD_SLOT_FIRST + 1);
                return 0;
            }
            break;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_APP_FULLSCREEN:
        SetFullScreen(hwnd, wp != 0);
        return 0;
    case WM_APP_SOUND:
        ApplySoundSetting(hwnd, wp != 0);
        return 0;
    case WM_APP_RESET_TOP:
        ResetTopScore();
        // The score line is part of the play picture. Title, options, and
        // game over keep their own pictures.
        if (gStage == Stage::Play) {
            Compose();
        }
        return 0;
    case WM_MEASUREITEM:
        if (OnMenuMeasure(lp)) {
            return TRUE;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_DRAWITEM:
        if (OnMenuDraw(lp)) {
            return TRUE;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    case WM_MENUSELECT:
        OnMenuSelect(hwnd, wp, lp);
        return 0;
    case WM_EXITMENULOOP:
        HideGearTip();
        return 0;
    case WM_KEYDOWN:
        // The in-game menu takes the keys while it is open. Held arrows
        // repeat; the other keys act once.
        if (GameMenuOpen() && (lp & (1 << 29)) == 0 && !UiOwnsKeyboard()) {
            const bool repeat = (lp & (1 << 30)) != 0;
            switch (wp) {
            case VK_UP:
                GameMenuPress(MenuMove::Up);
                break;
            case VK_DOWN:
                GameMenuPress(MenuMove::Down);
                break;
            case VK_LEFT:
                GameMenuPress(MenuMove::Left);
                break;
            case VK_RIGHT:
                GameMenuPress(MenuMove::Right);
                break;
            case VK_RETURN:
            case VK_SPACE:
                if (!repeat) {
                    GameMenuPress(MenuMove::Choose);
                }
                break;
            case VK_BACK:
                if (!repeat) {
                    GameMenuPress(MenuMove::Back);
                }
                break;
            default:
                break;
            }
            return 0;
        }
        // Bit 30 is set when the key was already down, so a repeat does not
        // flip the pause or the credit line twice. Alt belongs to the menu.
        // in_game_key runs before the pause skip, so V, S, and Space still
        // work while the picture is held.
        if ((lp & (1 << 30)) == 0 && (lp & (1 << 29)) == 0 && !UiOwnsKeyboard() &&
            WindowHasKeyboardFocus(hwnd)) {
            if ((wp == 'L' || wp == 'R') && gStage == Stage::Menu) {
                PressMenuKey(wp == 'L' ? MenuKey::L : MenuKey::R, GetKeyState(VK_SHIFT) < 0);
                return 0;
            }
            // in_game_key does not run in the demo.
            if (gStage == Stage::Play && DemoMode()) {
                return 0;
            }
            if (wp == 'V' && gStage == Stage::Play) {
                ToggleCreditLine();
                if (gPaused) {
                    Compose();
                }
                return 0;
            }
            if (wp == 'S' && gStage == Stage::Play) {
                // $1B4E. Toggle $1385 and clear $09BB. The rooms stay quiet.
                // The next options page hears the change.
                gSkipOptionsTune = !gSkipOptionsTune;
                gOptionsTuneHold = 0;
                return 0;
            }
            if (wp == VK_SPACE && (gStage == Stage::Play || gPaused)) {
                // $3C toggles $0105 during play. On the title picture Space
                // is still the fire button, so a pause from focus loss is
                // cleared here and that press does not also leave the picture.
                SetPaused(!gPaused);
                return 0;
            }
        }
        if (gPaused) {
            return 0;
        }
        if (gStage == Stage::Title && (wp == VK_SPACE || wp == VK_RETURN)) {
            // The title picture leaves on the fire button. Space is that
            // button here. The picture stays until the key is up, so the
            // options page does not see the same press.
            gTitleStart = true;
        }
        return 0;
    case WM_DEVICECHANGE:
        // Every top-level window hears DBT_DEVNODES_CHANGED when a device
        // comes or goes, a controller among them.
        NotePadDevicesChanged();
        return TRUE;
    case WM_DESTROY:
        // SetMenu(null) while full screen leaves the menu with us. An attached
        // menu is destroyed with the window.
        if (gMenu && GetMenu(hwnd) != gMenu) {
            DestroyMenu(gMenu);
        }
        gMenu = nullptr;
        // The timing test passes its settings on the command line. Saving
        // them would change the player's config file.
        if (!gTiming.on) {
            SaveConfig();
        }
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }
}

bool KeyDown(int vk) {
    if (UiOwnsKeyboard()) {
        return false;
    }
    return (GetAsyncKeyState(vk) & 0x8000) != 0;
}

void ApplySoundSetting(HWND hwnd, bool on) {
    if (on) {
        gConfig.sound = true;
        if (!StartAudio()) {
            gConfig.sound = false;
            MessageBoxW(hwnd, L"Could not read data\\sound.bin.", L"Bruce Lee Remake", MB_ICONERROR);
        } else if (gStage == Stage::Menu && gOptionsTunePlaying) {
            StartMenuMusic();
        }
    } else {
        gConfig.sound = false;
        StopAudio();
    }
    RefreshSettingsDialog();
}

void GiveStock() {
    // clear_work_ram writes 4 falls for the computer and 9 for a human opponent.
    g.lifeStock = gHumanOpponent ? 9 : 4;
    g.lives = g.lifeStock;
    gOpponentYielded = false;
    ResetOpponentIdle();
}

// $0746 to the first frame: clear_work_ram, init_hardware, and enter_room
// again, after the PLAYER page. The wipe starts the noise pointer over, so
// every new game reads the same noise for the same input.
bool StartNewGame(int room) {
    ClearWorkRamNoise();
    ResetScore();
    ResetCollectedLamps();
    ResetRoomBonus();
    ResetRun();
    if (!EnterRoom(room)) {
        return false;
    }
    GiveStock();
    // $0722 and clear_work_ram. Player 1 is Bruce, and $439F matches him.
    gBrucePlayer = 0;
    SnapshotWaitingPlayer();
    ForgetFighters();
    PlaceBruce();
    // enter_room ($0A6F) stores state 0 and timer 4. clear_work_ram left
    // $CB at 0, and a room entry does not reload it.
    g.action = 0;
    g.actionTimer = 4;
    g.repeat = 0;
    // init_hardware, after the PLAYER page. The word starts showing.
    ResetPlayerCaption();
    StartNoiseCounter();
    return true;
}

void BeginPlay() {
    StartNewGame(ClampedStartRoom());
    gStage = Stage::Play;
    Compose();
}

void BeginMenu(bool fresh) {
    // $06BD. $1385 nonzero leaves the page silent. Otherwise $09BB counts
    // down once per visit. Below zero the tune starts and $09BB reloads
    // with 4. The title picture is not this page, and it stays silent.
    gOptionsTunePlaying = false;
    if (!gSkipOptionsTune) {
        gOptionsTuneHold = static_cast<uint8_t>(gOptionsTuneHold - 1);
        if ((gOptionsTuneHold & 0x80) != 0) {
            gOptionsTuneHold = 4;
            gOptionsTunePlaying = true;
            StartMenuMusic();
        }
    }
    if (!gOptionsTunePlaying) {
        StopMenuMusic();
    }
    if (fresh) {
        gTwoPlayers = false;
        gHumanOpponent = false;
    }
    gMenuStart = false;
    gMenuIdle = 0;
    gHandLine = nullptr;
    // A key already held when the page appears waits for a fresh press.
    gPrevF3 = KeyDown(VK_F3);
    gPrevF5 = KeyDown(VK_F5);
    gStage = Stage::Menu;
    ComposeMenu(gTwoPlayers, gHumanOpponent, gHandLine);
}

void ShowGameOver(HWND hwnd) {
    ClearOutOfLives();
    gGameOverTail = false;
    gGameOverFrames = kGameOverLong;
    gStage = Stage::GameOver;
    // $03 and the live score, before between_lives flips either of them.
    ComposeGameOver(gBrucePlayer, g.score);
    SetWindowTextW(hwnd, L"Bruce Lee Remake");
}

// After the game-over wait. Score, falls, lamps, and the run counters start
// over. The top score stays. Play begins in the configured start room. When
// the title screen is on, the options page keeps the choices already made,
// the way $42CB and $42CC are copied back. The title picture is not shown.
void StartAfterGameOver(HWND hwnd) {
    ResetScore();
    ResetCollectedLamps();
    ResetRoomBonus();
    ResetRun();
    if (!EnterRoom(ClampedStartRoom())) {
        MessageBoxW(hwnd, L"Could not open the start room.", L"Bruce Lee Remake", MB_ICONERROR);
        return;
    }
    if (gConfig.showTitleScreen) {
        BeginMenu(false);
        return;
    }
    StartNewGame(ClampedStartRoom());
    Compose();
    gStage = Stage::Play;
}

// F1 is start, the cold start. clear_work_ram, then open_room, the options
// page. The title picture is only the boot screen before start, so this
// does not show it. $42CB and $42CC keep the two option choices. The top
// score stays, as it does after game over. The start room is the port's
// room 0: play begins there when the options page is left.
void RestartGame(HWND hwnd) {
    EndDemo();
    SetPaused(false);
    StopMenuMusic();
    ClearOutOfLives();
    ResetScore();
    ResetCollectedLamps();
    ResetRoomBonus();
    ResetRun();
    gTitleStart = false;
    gMenuStart = false;
    gAfterFall = false;
    gGameOverFrames = 0;
    gGameOverTail = false;
    gPlayerFrames = 0;
    gPrevF3 = false;
    gPrevF5 = false;
    // clear_work_ram zeros $09BB before open_room. The tune then starts
    // at once, unless S has set $1385.
    gOptionsTuneHold = 0;
    if (!EnterRoom(ClampedStartRoom())) {
        MessageBoxW(hwnd, L"Could not open the start room.", L"Bruce Lee Remake", MB_ICONERROR);
        return;
    }
    gShownRoom = -1;
    SetWindowTextW(hwnd, L"Bruce Lee Remake");
    BeginMenu(false);
}

void ShowPlayerPage(bool afterFall) {
    // $0729 and $0ED0. The PLAYER page resets the tune and clears the SID.
    StopMenuMusic();
    // clear_work_ram, after the options page and before play. A fall does
    // not take that path, so $09BB stays as the options page left it.
    if (!afterFall) {
        gOptionsTuneHold = 0;
    }
    gAfterFall = afterFall;
    gPlayerFrames = gTwoPlayers ? 43 : 21;
    gStage = Stage::Player;
    // A new game is player 1. After a fall $03 has already flipped when
    // the partner is still in, and the page names whoever will play next.
    if (!afterFall) {
        gBrucePlayer = 0;
    }
    ComposePlayerUp(gBrucePlayer);
}

// attract_demo. clear_work_ram, so the score, the lamps, and the falls
// start over, with 9 falls while OPPONENT is still selected. Then $0104
// becomes 0, the options are put aside, and room 0 opens. step_actors
// takes Bruce's stick and button from ($1D), which starts at $F300. That
// memory is zeros, so he holds every direction and the button and stands
// on his spawn until the fighters knock him out.
void BeginDemoState() {
    ResetScore();
    ResetCollectedLamps();
    ResetRoomBonus();
    ResetRun();
    GiveStock();
    gSavedTwoPlayers = gTwoPlayers;
    gSavedHumanOpponent = gHumanOpponent;
    gTwoPlayers = false;
    gHumanOpponent = false;
    gBrucePlayer = 0;
    SetDemoMode(true);
    gDemoExit = false;
}

void StartDemo() {
    StopMenuMusic();
    BeginDemoState();
    if (!EnterRoom(0)) {
        SetDemoMode(false);
        return;
    }
    SnapshotWaitingPlayer();
    DropFighters();
    PlaceBruce();
    // enter_room ($0A6F) stores state 0 and timer 4.
    g.action = 0;
    g.actionTimer = 4;
    ResetPlayerCaption();
    gShownRoom = -1;
    gStage = Stage::Play;
    Compose();
}

// Leaving the demo. $0104 is 1 again from clear_work_ram, and the options
// page copies $42CB and $42CC back.
void EndDemo() {
    if (!DemoMode()) {
        return;
    }
    SetDemoMode(false);
    SetForcedStick(-1, false);
    gTwoPlayers = gSavedTwoPlayers;
    gHumanOpponent = gSavedHumanOpponent;
    gDemoExit = false;
}

// Saving needs a game in play, paused or not. The attract demo is not one.
bool CanSave() {
    return gStage == Stage::Play && !DemoMode();
}

void ShowTitleNote(HWND hwnd, const std::wstring& note) {
    SetWindowTextW(hwnd, (L"Bruce Lee Remake - " + note).c_str());
    gTitleNoteUntil = GetTickCount64() + kTitleNoteMs;
}

std::wstring SlotLabel(int slot) {
    return slot == 0 ? std::wstring(L"the quick save") : L"slot " + std::to_wstring(slot);
}

// WM_COMMAND runs between logic frames, so the save never holds half a frame.
void SaveToSlot(HWND hwnd, int slot) {
    if (!CanSave()) {
        MessageBeep(MB_OK);
        return;
    }
    if (slot > 0 && SlotUsed(slot)) {
        const std::wstring ask = L"Replace slot " + std::to_wstring(slot) + L", " + SlotName(slot) + L"?";
        if (MessageBoxW(hwnd, ask.c_str(), L"Save game", MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2) != IDYES) {
            return;
        }
    }
    std::wstring error;
    if (!SaveSlot(slot, error)) {
        MessageBoxW(hwnd, error.c_str(), L"Bruce Lee Remake", MB_ICONERROR);
        return;
    }
    ShowTitleNote(hwnd, L"saved to " + SlotLabel(slot));
}

// Loading works from any screen. The save is read and checked first, and
// a damaged file leaves everything as it was. Then whatever was running
// stops, and play continues where the save was made.
void LoadFromSlot(HWND hwnd, int slot) {
    if (!SlotUsed(slot)) {
        MessageBeep(MB_OK);
        return;
    }
    SaveFile file;
    std::wstring error;
    if (!ReadSlot(slot, file, error)) {
        MessageBoxW(hwnd, (L"Could not load " + SlotLabel(slot) + L".\n\n" + error).c_str(),
                    L"Bruce Lee Remake", MB_ICONERROR);
        return;
    }
    EnterLoadedGame(file);
    RefreshSettingsDialog();
    ShowTitleNote(hwnd, L"loaded " + SlotLabel(slot));
}

// The checked save replaces the game, from whatever screen is showing.
void EnterLoadedGame(SaveFile& file) {
    EndDemo();
    CutSound();
    if (gPaused) {
        gPaused = false;
        SetAudioPaused(false);
    }
    gTitleStart = false;
    gMenuStart = false;
    gAfterFall = false;
    gPlayerFrames = 0;
    gGameOverFrames = 0;
    gGameOverTail = false;
    gOptionsTunePlaying = false;
    gHandLine = nullptr;
    ApplySaveGame(file);
    gStage = Stage::Play;
    gShownRoom = -1;
    if (gLoadedPaused) {
        gPaused = true;
        SetAudioPaused(true);
    }
    gPauseLockout = gLoadedLockout;
    Compose();
}

void PollMenu() {
    const bool f3 = KeyDown(VK_F3);
    const bool f5 = KeyDown(VK_F5);
    // title_loop accepts F7, and the joystick button on $DC01.
    const PadInput pads = ReadPad();
    const PadInput pads2 = ReadPad2();
    const bool start = KeyDown(VK_F7) || pads.fire || pads2.fire;
    if (f3 && !gPrevF3) {
        PressMenuKey(MenuKey::F3, false);
    }
    if (f5 && !gPrevF5) {
        PressMenuKey(MenuKey::F5, false);
    }
    gMenuIdle += 1;
    if (gMenuIdle == kHandWipe && gHandLine != nullptr) {
        gHandLine = nullptr;
        ComposeMenu(gTwoPlayers, gHumanOpponent, gHandLine);
    }
    if (gMenuIdle >= kMenuTimeout && !start) {
        StartDemo();
        return;
    }
    gPrevF3 = f3;
    gPrevF5 = f5;
    if (start) {
        gMenuStart = true;
    }
    if (gMenuStart && !start) {
        gMenuStart = false;
        ShowPlayerPage(false);
    }
}

// The in-game menu (gamemenu.cpp). It sets no game state: while it is open
// the main loop runs no logic frame and the sound holds, so the game under
// it, paused or not, is exactly as it was.
HWND gMenuWindow = nullptr;

void OpenMenu(HWND hwnd) {
    if (GameMenuOpen()) {
        return;
    }
    gMenuWindow = hwnd;
    SetAudioPaused(true);
    ShowGameMenu();
}

void CloseMenu() {
    if (!GameMenuOpen()) {
        return;
    }
    HideGameMenu();
    SetAudioPaused(gPaused);
    gMenuRelease = true;
}

bool MenuSave(int slot, std::wstring& error) {
    if (!CanSave()) {
        error = L"Saving needs a game in play.";
        return false;
    }
    return SaveSlot(slot, error);
}

bool MenuLoad(int slot, std::wstring& error) {
    SaveFile file;
    if (!ReadSlot(slot, file, error)) {
        return false;
    }
    CloseMenu();
    EnterLoadedGame(file);
    RefreshSettingsDialog();
    return true;
}

void MenuRestart() {
    CloseMenu();
    RestartGame(gMenuWindow);
}

void MenuExit() {
    PostMessageW(gMenuWindow, WM_CLOSE, 0, 0);
}

void MenuFullScreen(bool on) {
    SetFullScreen(gMenuWindow, on);
}

void MenuSound(bool on) {
    ApplySoundSetting(gMenuWindow, on);
    // The menu keeps the sound paused until it closes.
    SetAudioPaused(true);
}

void MenuResetTop() {
    ResetTopScore();
    if (gStage == Stage::Play) {
        Compose();
    }
}

void MenuSettingsChanged() {
    RefreshSettingsDialog();
}

// MenuShot=<folder> test hook: the picture with each menu page over it, as
// a 320 by 200 BMP per page, then the program ends.
bool WritePictureBmp(const std::wstring& path) {
    std::ofstream out(path, std::ios::binary);
    const uint32_t rowBytes = kWidth * 4;
    const uint32_t dataBytes = rowBytes * kHeight;
    const auto u32 = [&out](uint32_t v) { out.write(reinterpret_cast<const char*>(&v), 4); };
    const auto u16 = [&out](uint16_t v) { out.write(reinterpret_cast<const char*>(&v), 2); };
    out.write("BM", 2);
    u32(54 + dataBytes);
    u32(0);
    u32(54);
    u32(40);
    u32(kWidth);
    u32(kHeight);
    u16(1);
    u16(32);
    u32(0);
    u32(dataBytes);
    u32(2835);
    u32(2835);
    u32(0);
    u32(0);
    for (int y = kHeight - 1; y >= 0; --y) {
        out.write(reinterpret_cast<const char*>(g.pixels.data() + static_cast<size_t>(y) * kWidth), rowBytes);
    }
    return static_cast<bool>(out);
}

int RunMenuShots(const std::wstring& folder) {
    struct Shot {
        const char* page;
        int row;
        int rollMs;
        const wchar_t* name;
    };
    const Shot shots[] = {
        {"main", 0, 0, L"main.bmp"},
        {"main", 3, 0, L"main_settings.bmp"},
        {"save", 2, 0, L"save.bmp"},
        {"load", 1, 0, L"load.bmp"},
        {"settings", 0, 0, L"settings.bmp"},
        {"settings", 2, 90, L"settings_roll.bmp"},
        {"settings", 12, 0, L"settings_pad.bmp"},
        {"confirm", 0, 0, L"confirm.bmp"},
    };
    MakeDirectory(folder);
    bool ok = true;
    for (const Shot& shot : shots) {
        const std::vector<uint32_t> under = g.pixels;
        if (!GameMenuShowForTest(shot.page, shot.row, shot.rollMs)) {
            ok = false;
            continue;
        }
        DrawGameMenu();
        ok = WritePictureBmp(folder + L"\\" + shot.name) && ok;
        HideGameMenu();
        g.pixels = under;
    }
    return ok ? 0 : 1;
}

void SetUpGameMenu() {
    GameMenuActions actions;
    actions.canSave = CanSave;
    actions.save = MenuSave;
    actions.load = MenuLoad;
    actions.restart = MenuRestart;
    actions.exit = MenuExit;
    actions.setFullScreen = MenuFullScreen;
    actions.setSound = MenuSound;
    actions.resetTop = MenuResetTop;
    actions.settingsChanged = MenuSettingsChanged;
    actions.close = CloseMenu;
    SetGameMenuActions(actions);
}

// One Tick is one original logic frame, three PAL screens of 19656 cycles
// at 985248 Hz: 59.85ms. The pacer waits for a deadline that moves on by
// that much each Tick, so the time spent on the logic and on painting comes
// out of the wait instead of adding to it. A Tick that runs late is made up
// by a shorter wait. When the loop falls more than a Tick behind, for
// example while a dialog or a window drag held it, the deadline restarts
// from now instead of running Ticks back to back to catch up.
class FramePacer {
public:
    void Start() {
        QueryPerformanceFrequency(&freq_);
        step_ = static_cast<double>(freq_.QuadPart) * 3.0 * 19656.0 / 985248.0;
        timer_ = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (timer_ == nullptr) {
            // Before Windows 10 1803. A plain timer is as coarse as the
            // system tick, so ask for a 1ms tick while the game runs.
            timer_ = CreateWaitableTimerW(nullptr, TRUE, nullptr);
            coarse_ = timeBeginPeriod(1) == TIMERR_NOERROR;
        }
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        next_ = static_cast<double>(now.QuadPart);
    }

    void Wait() {
        next_ += step_;
        LARGE_INTEGER now{};
        QueryPerformanceCounter(&now);
        const double left = next_ - static_cast<double>(now.QuadPart);
        if (left <= 0.0) {
            if (-left > step_) {
                next_ = static_cast<double>(now.QuadPart);
            }
            return;
        }
        // Due times are negative for a relative wait, in 100ns units.
        LARGE_INTEGER due{};
        due.QuadPart = -static_cast<LONGLONG>(left * 1.0e7 / static_cast<double>(freq_.QuadPart));
        if (due.QuadPart < 0 && timer_ != nullptr &&
            SetWaitableTimer(timer_, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer_, INFINITE);
        } else {
            Sleep(static_cast<DWORD>(left * 1000.0 / static_cast<double>(freq_.QuadPart)));
        }
    }

    void Stop() {
        if (timer_ != nullptr) {
            CloseHandle(timer_);
            timer_ = nullptr;
        }
        if (coarse_) {
            timeEndPeriod(1);
            coarse_ = false;
        }
    }

private:
    LARGE_INTEGER freq_{};
    double step_ = 0.0;
    double next_ = 0.0;
    HANDLE timer_ = nullptr;
    bool coarse_ = false;
};

// The text after name= up to the next space, or empty.
std::wstring ArgText(const wchar_t* commandLine, const wchar_t* name) {
    const wchar_t* at = commandLine != nullptr ? wcsstr(commandLine, name) : nullptr;
    if (at == nullptr) {
        return {};
    }
    const wchar_t* start = at + wcslen(name);
    const wchar_t* end = start;
    while (*end != 0 && *end != L' ') {
        ++end;
    }
    return std::wstring(start, end);
}

// FNV-1a. The state log keeps one hash per frame, not the whole text.
uint64_t HashText(const std::string& text) {
    uint64_t h = 1469598103934665603ull;
    for (const char c : text) {
        h ^= static_cast<unsigned char>(c);
        h *= 1099511628211ull;
    }
    return h;
}

// The save tests, tests/run_saves.py. Each is a Name=Value on the trace
// command line.
//   SaveAt=K[,K...]   after logic frame K, write the save to SaveTo=<prefix>_K.sav
//   LoadGame=<file>   load that save before the first frame, from LoadFrom=title,
//                     menu, player, or gameover when given
//   ScriptSkip=K      start at frame K+1, on script line K+1. With LoadGame=
//                     this continues a save made after frame K
//   StateLog=<file>   one line per frame: the frame and a hash of the save text
//   StateDump=N       with StateDumpTo=<file>, the save text after frame N
//   SaveEvery=1       save and load again after every frame
//   LoadOptional=1    a load that fails is logged and the run goes on from
//                     the game it had, which must then be unchanged
//   SaveFolder=<dir>  slots live there instead of beside config.ini
struct SaveTest {
    std::vector<int> saveAt;
    std::wstring saveTo;
    std::wstring loadGame;
    std::wstring loadFrom;
    int skip = 0;
    std::wstring stateLog;
    int dumpAt = -1;
    std::wstring dumpTo;
    bool every = false;
    bool optional = false;
    std::ofstream log;

    void Read(const wchar_t* commandLine) {
        const std::wstring at = ArgText(commandLine, L"SaveAt=");
        for (size_t i = 0; i < at.size();) {
            size_t comma = at.find(L',', i);
            if (comma == std::wstring::npos) {
                comma = at.size();
            }
            saveAt.push_back(static_cast<int>(wcstol(at.substr(i, comma - i).c_str(), nullptr, 10)));
            i = comma + 1;
        }
        saveTo = ArgText(commandLine, L"SaveTo=");
        loadGame = ArgText(commandLine, L"LoadGame=");
        loadFrom = ArgText(commandLine, L"LoadFrom=");
        const std::wstring skipText = ArgText(commandLine, L"ScriptSkip=");
        skip = skipText.empty() ? 0 : static_cast<int>(wcstol(skipText.c_str(), nullptr, 10));
        stateLog = ArgText(commandLine, L"StateLog=");
        const std::wstring dump = ArgText(commandLine, L"StateDump=");
        dumpAt = dump.empty() ? -1 : static_cast<int>(wcstol(dump.c_str(), nullptr, 10));
        dumpTo = ArgText(commandLine, L"StateDumpTo=");
        every = ArgText(commandLine, L"SaveEvery=") == L"1";
        optional = ArgText(commandLine, L"LoadOptional=") == L"1";
        if (!stateLog.empty()) {
            log.open(stateLog, std::ios::binary);
        }
    }

    bool Write(int frame, std::string& error) {
        std::wstring why;
        const std::wstring path = saveTo + L"_" + std::to_wstring(frame) + L".sav";
        if (!WriteTextFile(path, SaveGameText(true), why)) {
            for (const wchar_t c : why) {
                error += c < 128 ? static_cast<char>(c) : '?';
            }
            return false;
        }
        return true;
    }

    // After each frame, and once after a load for frame skip.
    bool AfterFrame(int frame, std::string& error) {
        if (every) {
            SaveFile file;
            if (!ReadSaveGame(SaveGameText(true), file, error)) {
                return false;
            }
            ApplySaveGame(file);
        }
        for (const int k : saveAt) {
            if (k == frame && !Write(frame, error)) {
                return false;
            }
        }
        if (log.is_open() || frame == dumpAt) {
            const std::string text = SaveGameText(false);
            if (log.is_open()) {
                char line[48];
                std::snprintf(line, sizeof line, "%d %016llX\n", frame,
                              static_cast<unsigned long long>(HashText(text)));
                log << line;
            }
            if (frame == dumpAt && !dumpTo.empty()) {
                std::wstring why;
                WriteTextFile(dumpTo, text, why);
            }
        }
        return true;
    }

    // The screen the load happens from. Play is the trace's own state.
    void EnterStage() {
        if (loadFrom == L"title") {
            gStage = Stage::Title;
        } else if (loadFrom == L"menu") {
            BeginMenu(true);
        } else if (loadFrom == L"player") {
            ShowPlayerPage(true);
        } else if (loadFrom == L"gameover") {
            ShowGameOver(nullptr);
        }
    }

    bool Load(std::string& error) {
        std::string text;
        if (!ReadTextFile(loadGame, text)) {
            error = "could not read the save";
            return false;
        }
        SaveFile file;
        if (!ReadSaveGame(text, file, error)) {
            return false;
        }
        EnterStage();
        EnterLoadedGame(file);
        return true;
    }
};

void StartTiming(const wchar_t* commandLine) {
    gTiming.path = ArgText(commandLine, L"TimingLog=");
    if (gTiming.path.empty()) {
        return;
    }
    gTiming.on = true;
    const std::wstring ticks = ArgText(commandLine, L"TimingTicks=");
    if (!ticks.empty() && _wtoi(ticks.c_str()) > 0) {
        gTiming.ticks = _wtoi(ticks.c_str());
    }
    const std::wstring load = ArgText(commandLine, L"TimingPaintMs=");
    if (!load.empty()) {
        gTiming.paintLoadMs = _wtof(load.c_str());
    }
    QueryPerformanceFrequency(&gTiming.freq);
}

// Called after each paint, with the counter read just before it.
void RecordTiming(HWND hwnd, LONGLONG paintStart) {
    const double perMs = 1000.0 / static_cast<double>(gTiming.freq.QuadPart);
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    while (static_cast<double>(now.QuadPart - paintStart) * perMs < gTiming.paintLoadMs) {
        QueryPerformanceCounter(&now);
    }
    if (gTiming.last != 0) {
        gTiming.period.push_back(static_cast<double>(paintStart - gTiming.last) * perMs);
        gTiming.paint.push_back(static_cast<double>(now.QuadPart - paintStart) * perMs);
    }
    gTiming.last = paintStart;
    if (static_cast<int>(gTiming.period.size()) < gTiming.ticks) {
        return;
    }
    FILE* file = nullptr;
    if (_wfopen_s(&file, gTiming.path.c_str(), L"w") == 0 && file != nullptr) {
        fprintf(file, "# period_ms paint_ms\n");
        for (size_t i = 0; i < gTiming.period.size(); ++i) {
            fprintf(file, "%.3f %.3f\n", gTiming.period[i], gTiming.paint[i]);
        }
        fclose(file);
    }
    gTiming.period.clear();
    DestroyWindow(hwnd);
}

}  // namespace

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR commandLine, int show) {
    // Gamepad names come from the Windows Runtime. That init has to be the
    // first COM init on this thread, before the screenshot and picture loads.
    PadSession pads;
    LoadConfig(commandLine);
    const std::wstring saveFolder = ArgText(commandLine, L"SaveFolder=");
    if (!saveFolder.empty()) {
        SetSaveFolder(saveFolder);
    }
    // SlotNames=1 writes what the two slot menus would list, the quick
    // save first, to Out= and ends. tests/run_saves.py checks it.
    if (ArgText(commandLine, L"SlotNames=") == L"1") {
        std::ofstream names(ArgText(commandLine, L"Out="), std::ios::binary);
        for (int slot = 0; slot <= kSaveSlots; ++slot) {
            const std::wstring name = SlotName(slot);
            std::string narrow;
            for (const wchar_t c : name) {
                narrow += c < 128 ? static_cast<char>(c) : '?';
            }
            names << slot << " " << (SlotUsed(slot) ? "used" : "free") << " " << narrow << "\n";
        }
        return names ? 0 : 1;
    }
    // The trace runs read no gamepad. The tests start many of them at once,
    // and gamepad discovery in Windows.Gaming.Input can fault under that
    // load. A test run that does fail ends without the crash dialog.
    const bool traceRun = commandLine != nullptr && wcsstr(commandLine, L"Oracle=") != nullptr;
    if (traceRun) {
        SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    } else {
        SyncGamepads();
    }
    // StartRoom is $29, counting from 0. 0 is the opening room.
    g.frames = LoadFile(L"bruce.bin", static_cast<size_t>(kFrames * 2 * kFrameBytes));
    // front.bin holds the PLAYER page. A fall shows it even when the title is skipped.
    if (g.frames.empty() || !LoadFighters() || !LoadFront() || !EnterRoom(ClampedStartRoom())) {
        MessageBoxW(nullptr, L"Could not read data\\bruce.bin, the fighter pictures, the player page, and the room files.",
                    L"Bruce Lee Remake", MB_ICONERROR);
        return 1;
    }
    g.pixels.assign(static_cast<size_t>(kWidth * kHeight), kPalette[0x0B]);
    // room00.vsf: Bruce at the spawn, the ninja in the left walk.
    // Stick= is the $98 nibble (default right, $07). Fire=1 holds $9B.
    // Frames= is the logic-frame count (default 24). The window never opens.
    const bool oracleRoom00 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room00") != nullptr;
    const bool oracleRoom17 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room17") != nullptr;
    const bool oracleRoom15 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room15") != nullptr;
    const bool oracleRoom06 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room06") != nullptr;
    const bool oracleRoom04 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room04") != nullptr;
    const bool oracleRoom10 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room10") != nullptr;
    const bool oracleRoom14 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room14") != nullptr;
    const bool oracleRoom12 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room12") != nullptr;
    const bool oracleRoom05 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room05") != nullptr;
    const bool oracleRoom16 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room16") != nullptr;
    const bool oracleRoom07 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room07") != nullptr;
    const bool oracleRoom02 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room02") != nullptr;
    const bool oracleRoom08 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room08") != nullptr;
    const bool oracleRoom01 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room01") != nullptr;
    const bool oracleRoom13 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room13") != nullptr;
    const bool oracleRoom03 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room03") != nullptr;
    const bool oracleRoom09 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room09") != nullptr;
    const bool oracleRoom11 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room11") != nullptr;
    const bool oracleRoom19 = commandLine != nullptr && wcsstr(commandLine, L"Oracle=room19") != nullptr;
    if (oracleRoom00 || oracleRoom17 || oracleRoom15 || oracleRoom06 || oracleRoom04
        || oracleRoom10 || oracleRoom14 || oracleRoom12 || oracleRoom05 || oracleRoom16
        || oracleRoom07 || oracleRoom02 || oracleRoom08 || oracleRoom01 || oracleRoom13
        || oracleRoom03 || oracleRoom09 || oracleRoom11 || oracleRoom19) {
        int stick = 0x07;
        int frames = 24;
        bool fireHeld = false;
        const bool named = wcsstr(commandLine, L"Stick=") != nullptr
            || wcsstr(commandLine, L"Frames=") != nullptr
            || wcsstr(commandLine, L"Fire=") != nullptr;
        if (const wchar_t* stickArg = wcsstr(commandLine, L"Stick=")) {
            stick = static_cast<int>(wcstol(stickArg + 6, nullptr, 16)) & 0x0F;
        }
        if (const wchar_t* frameArg = wcsstr(commandLine, L"Frames=")) {
            frames = static_cast<int>(wcstol(frameArg + 7, nullptr, 10));
        }
        if (const wchar_t* fireArg = wcsstr(commandLine, L"Fire=")) {
            fireHeld = wcstol(fireArg + 5, nullptr, 10) != 0;
        }
        // Seed= walks the same stick and fire sequence the VICE script uses.
        int seed = -1;
        if (const wchar_t* seedArg = wcsstr(commandLine, L"Seed=")) {
            seed = static_cast<int>(wcstol(seedArg + 5, nullptr, 10));
        }
        // Script= is one stick per line, hex, with an optional fire 0 or 1.
        // Frame 1 uses the first line. The same file drives the VICE capture.
        std::vector<int> scriptStick;
        std::vector<int> scriptFire;
        // Columns 3 and 4 are the other port, a human opponent's stick and fire.
        std::vector<int> scriptStick2;
        std::vector<int> scriptFire2;
        wchar_t scriptStem[80] = {};
        if (const wchar_t* scriptArg = wcsstr(commandLine, L"Script=")) {
            const wchar_t* start = scriptArg + 7;
            const wchar_t* end = start;
            while (*end != 0 && *end != L' ') {
                ++end;
            }
            char path[260] = {};
            size_t n = 0;
            for (const wchar_t* p = start; p != end && n + 1 < 260; ++p) {
                path[n++] = static_cast<char>(*p);
            }
            const char* slash = path;
            for (const char* p = path; *p != 0; ++p) {
                if (*p == '\\' || *p == '/') {
                    slash = p + 1;
                }
            }
            size_t stem = 0;
            for (const char* p = slash; *p != 0 && *p != '.' && stem + 1 < 80; ++p) {
                scriptStem[stem++] = static_cast<wchar_t>(*p);
            }
            std::ifstream scriptFile(path);
            std::string line;
            while (std::getline(scriptFile, line)) {
                if (line.empty() || line[0] == '#') {
                    continue;
                }
                std::istringstream row(line);
                std::string stickText;
                if (!(row >> stickText)) {
                    continue;
                }
                int fireBit = 0;
                row >> fireBit;
                scriptStick.push_back(static_cast<int>(std::stoi(stickText, nullptr, 16)) & 0x0F);
                scriptFire.push_back(fireBit);
                std::string stick2Text;
                int fire2Bit = 0;
                if (row >> stick2Text) {
                    row >> fire2Bit;
                    scriptStick2.push_back(static_cast<int>(std::stoi(stick2Text, nullptr, 16)) & 0x0F);
                } else {
                    scriptStick2.push_back(0x0F);
                }
                scriptFire2.push_back(fire2Bit);
            }
        }
        unsigned rng = static_cast<unsigned>(seed);
        const auto takeInput = [&rng](int& outStick, bool& outFire) {
            rng = rng * 1664525u + 1013904223u;
            static const int kDir[9] = {0x0F, 0x0E, 0x0D, 0x0B, 0x07, 0x0A, 0x06, 0x09, 0x05};
            outStick = kDir[(rng >> 24) % 9];
            outFire = ((rng >> 16) & 1u) != 0;
        };
        if (frames < 1) {
            frames = 1;
        }
        if (frames > 240 && scriptStick.empty()) {
            frames = 240;
        }
        // A played path across several rooms, from the first room, runs long.
        if (frames > 200000) {
            frames = 200000;
        }
        bool keepPlant = false;
        // Snap= plants that snapshot instead of the room's usual one. The
        // path may contain spaces; it runs until the next Name= flag.
        wchar_t snapPath[260] = {};
        bool snapOverride = false;
        if (const wchar_t* snapArg = wcsstr(commandLine, L"Snap=")) {
            const wchar_t* start = snapArg + 5;
            const wchar_t* end = start;
            while (*end != 0) {
                if (*end == L' ') {
                    bool flag = false;
                    for (const wchar_t* peek = end + 1; *peek != 0 && *peek != L' '; ++peek) {
                        if (*peek == L'=') {
                            flag = true;
                            break;
                        }
                    }
                    if (flag) {
                        break;
                    }
                }
                ++end;
            }
            // A path with a space arrives quoted, so the closing quote ends it too.
            while (end > start && (end[-1] == L' ' || end[-1] == L'"')) {
                --end;
            }
            const size_t n = static_cast<size_t>(end - start);
            if (n > 0 && n < 260) {
                wcsncpy_s(snapPath, start, n);
                snapOverride = true;
            }
        }
        // Poke=ADDR:VAL, hex, any number of times.
        for (const wchar_t* poke = wcsstr(commandLine, L"Poke="); poke != nullptr;
             poke = wcsstr(poke + 5, L"Poke=")) {
            wchar_t* colon = nullptr;
            const long addr = wcstol(poke + 5, &colon, 16);
            if (colon != nullptr && *colon == L':') {
                AddSnapshotPoke(static_cast<int>(addr), static_cast<int>(wcstol(colon + 1, nullptr, 16)));
            }
        }
        if (snapOverride) {
            keepPlant = PlantSnapshotTrace(snapPath);
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom19) {
            // room19.vsf. Inside the flame recolor. Bruce is mid standing jump.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room19.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom11) {
            // room11.vsf. At the wait, fighters held off. Bruce is on the bottom floor.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room11.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom09) {
            // room09.vsf. Inside the score refresh, fighters held off. Bruce is on the floor.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room09.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom03) {
            // room03.vsf. At the wait, fighters held off. Bruce is on the bottom floor.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room03.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom13) {
            // room13.vsf. At the wait, fighters held off. The floors are mid-travel.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room13.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom01) {
            // room01.vsf. At the wait. The ninja is sixty counts from waking.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room01.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom08) {
            // room08.vsf. At the wait, fighters held off. Bruce is on the upper floor.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room08.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom02) {
            // room02.vsf. At the wait. The ninja is fifty-two counts from waking.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room02.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom07) {
            // room07.vsf. At the wait. The ninja is fifteen counts from waking.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room07.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom05) {
            // room05.vsf. Inside the overlap. The ninja is mid strike.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room05.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom16) {
            // room16.vsf. Yamo is finishing his appearance on Bruce's cell.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room16.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom12) {
            // room12.vsf. Both fighters are chasing, one on each side of Bruce.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room12.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom10) {
            // room10.vsf. The ninja is chasing. Yamo is twelve counts from waking.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room10.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom14) {
            // room14.vsf. Yamo is materializing on Bruce's cell.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room14.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom04) {
            // room04.vsf. The wait at $1C34. Bruce faces left. Both fighters are off.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room04.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom06) {
            // room06.vsf. Yamo is sidestepping beside Bruce. The ninja is off.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room06.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom15) {
            // room15.vsf. Yamo is mid flying kick, and the ninja is beside him.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room15.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else if (oracleRoom17) {
            // room17 2.vsf. Bruce is on the ladder. Both fighters are inactive,
            // and hold-off keeps them there with the bytes the snapshot left.
            keepPlant = PlantSnapshotTrace(LR"(referencematerial\emulatorsnapshots\room17 2.vsf)");
            if (!keepPlant) {
                return 1;
            }
        } else {
            g.x = 0x1A * 2 - 24;
            g.y = 0xC4 - 21;
            g.facing = 1;
            g.pose = 0;
            PlantRoom00Trace();
        }
        if (!keepPlant) {
            g.action = 0;
            g.actionTimer = 0;
            g.prevState = 0;
            g.repeat = 6;
            g.hold = 0;
            g.health = 0x24;
            g.fallSlide = 0;
        }
        // Demo=1 is the attract demo from its first frame: attract_demo,
        // then room 0 from a cold start. Script= should hold "0 1", the
        // zeros at $F300.
        if (wcsstr(commandLine, L"Demo=1") != nullptr) {
            BeginDemoState();
            if (!EnterRoom(0)) {
                return 1;
            }
            SnapshotWaitingPlayer();
            DropFighters();
            PlaceBruce();
            g.action = 0;
            g.actionTimer = 4;
            ResetPlayerCaption();
        }
        // Start=1 is a new game left from the options page with the button:
        // clear_work_ram, then room 0 from a cold start. Poke= gives the
        // options the page had, $42C9 two players, $42CA a human opponent,
        // and $1383/$1384 the handedness.
        if (wcsstr(commandLine, L"Start=1") != nullptr) {
            gTwoPlayers = SnapshotPokeValue(0x42C9, 0) != 0;
            gHumanOpponent = SnapshotPokeValue(0x42CA, 0) != 0;
            SetLeftHanded(0, SnapshotPokeValue(0x1383, 1) == 0);
            SetLeftHanded(1, SnapshotPokeValue(0x1384, 1) == 0);
            // Keys=F3,F5,L,R with S in front for Shift (SL, SR), pressed in order
            // on the options page before the button. F7 is the start itself.
            int lastKeyRow = -1;
            bool lastKeyShift = false;
            if (const wchar_t* keys = wcsstr(commandLine, L"Keys=")) {
                for (const wchar_t* k = keys + 5; *k != 0 && *k != L' ';) {
                    bool shift = false;
                    if (*k == L'S') {
                        shift = true;
                        ++k;
                    }
                    // The key's keyboard matrix row: F3, F5, and F7 are row 0,
                    // R row 2, and L row 5. Left Shift is row 1.
                    int row = 0;
                    if (k[0] == L'F' && (k[1] == L'3' || k[1] == L'5' || k[1] == L'7')) {
                        if (k[1] != L'7') {
                            PressMenuKey(k[1] == L'3' ? MenuKey::F3 : MenuKey::F5, shift);
                        }
                        k += 2;
                    } else if (*k == L'L' || *k == L'R') {
                        PressMenuKey(*k == L'L' ? MenuKey::L : MenuKey::R, shift);
                        row = *k == L'L' ? 5 : 2;
                        ++k;
                    } else {
                        return 1;
                    }
                    lastKeyRow = row;
                    lastKeyShift = shift;
                    if (*k == L',') {
                        ++k;
                    }
                }
            }
            // The memory the options page leaves, for the bytes the new game
            // does not write, such as the stack in page 1.
            if (!PlantSnapshotNoise(LR"(referencematerial\emulatorsnapshots\boot02_menu.vsf)", false)) {
                return 1;
            }
            // read_stick stores the row byte in $010D while a key is down
            // ($13C4), and scan_keyboard shifts it left once a row, from row
            // 7 down, until it reaches a row with a key other than Shift.
            // clear_work_ram stops at $F5, so the last key's byte stays.
            if (lastKeyRow >= 0) {
                int v = 0xFF & ~(1 << lastKeyRow) & ~(lastKeyShift ? 0x02 : 0);
                for (int row = 7; row >= 0; --row) {
                    const bool down = (v & 0x80) == 0;
                    v = (v << 1) & 0xFF;
                    if (down && row == lastKeyRow) {
                        break;
                    }
                }
                NoisePoke(0x010D, v);
            }
            if (!StartNewGame(0)) {
                return 1;
            }
        }
        SetForcedStick(stick, fireHeld);
        wchar_t logPath[160];
        wchar_t snapStem[80] = {};
        if (snapOverride) {
            const wchar_t* slash = snapPath;
            for (const wchar_t* p = snapPath; *p != 0; ++p) {
                if (*p == L'\\' || *p == L'/') {
                    slash = p + 1;
                }
            }
            size_t n = 0;
            for (const wchar_t* p = slash; *p != 0 && n + 1 < 80; ++p) {
                if ((p[0] == L'.' && p[1] == L'v') || *p == L' ') {
                    if (*p == L' ') {
                        snapStem[n++] = L'_';
                    }
                    if (*p == L'.') {
                        break;
                    }
                    continue;
                }
                snapStem[n++] = *p;
            }
            snapStem[n] = 0;
        }
        if (snapOverride) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_%s_%02X%s.txt",
                       snapStem, stick, fireHeld ? L"_fire" : L"");
        } else if (scriptStem[0] != 0) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_%s.txt", scriptStem);
        } else if (seed >= 0 && oracleRoom00) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room00_seed%d.txt", seed);
        } else if (oracleRoom19) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room19_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom11) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room11_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom09) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room09_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom03) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room03_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom13) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room13_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom01) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room01_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom08) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room08_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom02) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room02_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom07) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room07_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom05) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room05_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom16) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room16_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom12) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room12_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom10) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room10_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom14) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room14_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom04) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room04_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom06) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room06_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom15) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room15_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (oracleRoom17) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_room17_%02X%s.txt",
                       stick, fireHeld ? L"_fire" : L"");
        } else if (!named) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port.txt");
        } else if (fireHeld) {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_%02X_fire.txt", stick);
        } else {
            swprintf_s(logPath, L"D:\\CursorApps\\BruceLee\\tmp\\oracle_port_%02X.txt", stick);
        }
        // Out= names the trace file instead, relative to the working folder,
        // and skips the noise log. tests/run_traces.py uses it. The path ends
        // at the next space or quote.
        if (const wchar_t* outArg = wcsstr(commandLine, L"Out=")) {
            const wchar_t* start = outArg + 4;
            size_t n = 0;
            while (start[n] != 0 && start[n] != L' ' && start[n] != L'"' && n + 1 < 160) {
                logPath[n] = start[n];
                ++n;
            }
            logPath[n] = 0;
        } else {
            BeginNoiseLog(L"D:\\CursorApps\\BruceLee\\tmp\\port_nb.txt");
        }
        std::ofstream out(logPath);
        if (seed >= 0) {
            out << "seed " << seed << "\n";
        } else {
            out << "stick " << stick << " fire " << (fireHeld ? 1 : 0) << "\n";
        }
        // Sync=FILE replays the noise pointer and $D01E from a VICE recording
        // made with the logger's sync flag. The events go to tmp/port_sync.txt.
        if (const wchar_t* syncArg = wcsstr(commandLine, L"Sync=")) {
            char syncPath[260] = {};
            size_t n = 0;
            for (const wchar_t* p = syncArg + 5; *p != 0 && *p != L' ' && *p != L'"' && n + 1 < 260; ++p) {
                syncPath[n++] = static_cast<char>(*p);
            }
            if (!LoadSync(syncPath, L"D:\\CursorApps\\BruceLee\\tmp\\port_sync.txt")) {
                return 1;
            }
        }
        SaveTest saves;
        saves.Read(commandLine);
        if (saves.skip > 0 && seed >= 0) {
            // The seeded inputs of the frames before the save.
            for (int i = 0; i < saves.skip; ++i) {
                int s = stick;
                bool f = fireHeld;
                takeInput(s, f);
            }
        }
        if (!saves.loadGame.empty()) {
            std::string error;
            if (!saves.Load(error)) {
                out << "error " << error << "\n";
                if (!saves.optional) {
                    return 3;
                }
                // The game this run had is still in place. It continues
                // from its first frame.
                saves.skip = 0;
            } else if (!saves.AfterFrame(saves.skip, error)) {
                out << "error " << error << "\n";
                return 3;
            }
        }
        for (int frame = saves.skip + 1; frame <= frames; ++frame) {
            if (!scriptStick.empty()) {
                const size_t at = static_cast<size_t>(frame - 1);
                const size_t i = at < scriptStick.size() ? at : scriptStick.size() - 1;
                SetForcedStick(scriptStick[i], scriptFire[i] != 0);
                SetForcedStick2(scriptStick2[i], scriptFire2[i] != 0);
                out << "input " << scriptStick[i] << " " << (scriptFire[i] != 0 ? 1 : 0) << "\n";
            } else if (seed >= 0) {
                int seeded = stick;
                bool seededFire = fireHeld;
                takeInput(seeded, seededFire);
                SetForcedStick(seeded, seededFire);
                out << "input " << seeded << " " << (seededFire ? 1 : 0) << "\n";
            }
            SetNoiseFrame(frame);
            Tick();
            const TraceBody bruce = TraceBruce();
            const TraceBody yamo = TraceYamo();
            const TraceBody ninja = TraceNinja();
            out << "frame " << frame << "\n";
            out << "room " << g.roomId << "\n";
            out << "bruce " << bruce.xpos << " " << bruce.ypos << " " << bruce.facing << " "
                << bruce.action << " " << bruce.timer << " " << bruce.pose << " " << bruce.hit << "\n";
            out << "yamo " << (yamo.on ? 1 : 0) << " " << yamo.xpos << " " << yamo.ypos << " "
                << yamo.facing << " " << yamo.action << " " << yamo.timer << " " << yamo.hit << " "
                << yamo.pose << "\n";
            out << "ninja " << ninja.xpos << " " << ninja.ypos << " " << ninja.facing << " "
                << ninja.action << " " << ninja.timer << " " << ninja.pose << " " << ninja.hit << "\n";
            out << "hp " << bruce.health << " " << yamo.health << " " << ninja.health << "\n";
            out << "score " << (g.score & 0xFFFFFF) << " " << (g.lives & 0xFF) << "\n";
            out << "hold " << bruce.hold << " " << yamo.hold << " " << ninja.hold << "\n";
            out << "clock " << FrameStartRaster() << "\n";
            out << "visit " << NoisePeek(0x87) << " " << NoisePeek(0x88) << "\n";
            out << "opp " << (gHumanOpponent && !gOpponentYielded ? 1 : 0) << " " << OpponentIdle()
                << " " << (WaitingLives() & 0xFF) << "\n";
            int fx[9];
            DescribeFxVoices(fx);
            out << "fx";
            for (const int v : fx) {
                out << " " << v;
            }
            out << "\n";
            if (g.roomId == 18) {
                int bolt[8];
                ReadBolts(bolt);
                out << "bolt";
                for (int b : bolt) {
                    out << " " << b;
                }
                out << "\n";
            }
            std::string saveError;
            if (!saves.AfterFrame(frame, saveError)) {
                out << "error " << saveError << "\n";
                return 3;
            }
        }
        EndSync();
        return out ? 0 : 1;
    }
    gTitle = LoadFile(L"title.bin", 8000);
    if (gConfig.showTitleScreen) {
        if (gTitle.empty()) {
            MessageBoxW(nullptr, L"Could not read data\\title.bin.", L"Bruce Lee Remake", MB_ICONERROR);
            return 1;
        }
        ComposeTitle(gTitle.data());
        gStage = Stage::Title;
    } else {
        PlaceBruce();
        ResetPlayerCaption();
        Compose();
        gStage = Stage::Play;
    }
    SetUpGameMenu();
    {
        const std::wstring shots = ArgText(commandLine, L"MenuShot=");
        if (!shots.empty()) {
            return RunMenuShots(shots);
        }
    }

    if (!StartAudio()) {
        MessageBoxW(nullptr, L"Could not read data\\sound.bin.", L"Bruce Lee Remake", MB_ICONERROR);
        return 1;
    }

    if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, &gFactory))) {
        StopAudio();
        return 1;
    }

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    // Without this, a double-click arrives as two clicks and never toggles.
    wc.style = CS_DBLCLKS;
    // IDC_ARROW follows UNICODE, so it is a narrow pointer unless that macro
    // is set. 32512 is the arrow cursor, passed wide to match LoadCursorW.
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    // Resource 1 in BruceLee.rc. Windows takes the small size from it too.
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    wc.lpszClassName = L"BruceLeeWindow";
    RegisterClassW(&wc);

    ApplyAppTheme(nullptr);
    gMenu = CreateAppMenu();
    RECT rc{0, 0, kWidth * 3, kHeight * 3};
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, TRUE);
    // Hidden until the fullscreen choice is applied, so the windowed frame
    // does not flash up when FullScreen is on.
    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"Bruce Lee Remake",
        WS_OVERLAPPEDWINDOW,
        80, 80,
        rc.right - rc.left, rc.bottom - rc.top,
        nullptr, gMenu, inst, nullptr);
    if (!hwnd) {
        DestroyMenu(gMenu);
        gMenu = nullptr;
        StopAudio();
        return 1;
    }
    gHwnd = hwnd;
    ApplyAppTheme(hwnd);
    HACCEL accel = CreateAppAccelerators();
    // The welcome wizard runs while this window is still hidden, so the
    // title does not sit behind it. A quit there leaves the window unshown.
    if (gConfig.firstTimeRun && !ShowIntroWizard(hwnd)) {
        DestroyWindow(hwnd);
        if (accel) {
            DestroyAcceleratorTable(accel);
        }
        ReleaseUi();
        StopAudio();
        ReleaseTarget();
        gFactory->Release();
        gFactory = nullptr;
        return 0;
    }
    if (gConfig.fullScreen) {
        SetFullScreen(hwnd, true);
    }
    ShowWindow(hwnd, gFullScreen ? SW_SHOW : show);
    // ShowWindow can put a hidden window back on its created rect.
    RefitFullScreen(hwnd);
    gRunLoop = true;

    MSG msg{};
    bool running = true;
    StartTiming(commandLine);
    FramePacer pacer;
    pacer.Start();
    while (running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                running = false;
                break;
            }
            // Esc in Settings closes it. On the game it opens the in-game
            // menu, and in the menu it goes back a page, closing it from the
            // main page. A held Esc does not repeat.
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && SettingsContains(msg.hwnd)) {
                CloseSettings();
                continue;
            }
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_ESCAPE && msg.hwnd == hwnd) {
                if ((msg.lParam & (1 << 30)) == 0) {
                    if (GameMenuOpen()) {
                        GameMenuPress(MenuMove::Back);
                    } else {
                        OpenMenu(hwnd);
                    }
                }
                continue;
            }
            // A held F12 repeats. Each repeat would write another file.
            if (msg.message == WM_KEYDOWN && msg.wParam == VK_F12 && (msg.lParam & (1 << 30)) != 0) {
                continue;
            }
            if (accel && TranslateAcceleratorW(hwnd, accel, &msg)) {
                continue;
            }
            if (SettingsDialogMessage(&msg)) {
                continue;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (!running) {
            break;
        }
        if (gTitleNoteUntil != 0 && GetTickCount64() >= gTitleNoteUntil) {
            gTitleNoteUntil = 0;
            gShownRoom = -1;
            if (gStage != Stage::Play) {
                SetWindowTextW(hwnd, L"Bruce Lee Remake");
            }
        }
        if (gTitleNoteUntil == 0 && gStage == Stage::Play && g.roomId != gShownRoom) {
            gShownRoom = g.roomId;
            wchar_t title[40];
            swprintf_s(title, L"Bruce Lee Remake - room %d", g.roomId);
            SetWindowTextW(hwnd, title);
        }
        BeginPadFrame();
        const bool gameFocus = WindowHasKeyboardFocus(hwnd);
        if (!gameFocus) {
            gMenuArmed = false;
        }
        // PauseOnFocusLoss=False on the command line keeps the frame moving
        // while another program is in front. Settings is still this program.
        if (!ApplicationHasKeyboardFocus() && gConfig.pauseOnFocusLoss) {
            SetPaused(true);
        }
        // Settings is another window of this program, so View still reaches
        // it there. Another program in front leaves the pad unread.
        if (gameFocus || UiOwnsKeyboard()) {
            PadInput pad = ReadPad();
            const PadInput pad2 = ReadPad2();
            if (gameFocus) {
                // A fresh press of the menu button opens the in-game menu,
                // and the next one closes it. The menu reads both pads.
                const bool menuButton = pad.menu || pad2.menu;
                if (gMenuArmed && menuButton && !gPrevMenu) {
                    if (GameMenuOpen()) {
                        CloseMenu();
                    } else {
                        OpenMenu(hwnd);
                    }
                }
                gPrevMenu = menuButton;
                gMenuArmed = true;
                GameMenuPads(pad, pad2);
            }
            pad.view = pad.view || pad2.view;
            if (gViewArmed && pad.view && !gPrevView) {
                if (SettingsIsOpen()) {
                    CloseSettings();
                } else {
                    ToggleSettings(hwnd);
                }
            }
            gPrevView = pad.view;
            gViewArmed = true;
        } else {
            gViewArmed = false;
        }
        // The button that closed the menu is let go before the game moves.
        if (gMenuRelease && !GameMenuOpen()) {
            const bool held = ReadPad().fire || ReadPad2().fire || KeyDown(VK_RETURN) || KeyDown(VK_SPACE) ||
                              KeyDown(VK_RCONTROL) || KeyDown(VK_LCONTROL);
            gMenuRelease = held;
        }
        if (GameMenuOpen() || gMenuRelease) {
            // The menu holds every stage. Nothing under it moves.
        } else if (!gPaused) {
            if (gStage == Stage::Title) {
                const bool space = KeyDown(VK_SPACE);
                const bool enter = KeyDown(VK_RETURN);
                const bool fire = space || enter || ReadPad().fire || ReadPad2().fire;
                if (fire) {
                    gTitleStart = true;
                }
                // The picture stays until fire is up. A on the pad is that
                // button, the same as Space.
                if (gTitleStart && !fire) {
                    gTitleStart = false;
                    BeginMenu(true);
                }
            } else if (gStage == Stage::Menu) {
                PollMenu();
            } else if (gStage == Stage::Player) {
                gPlayerFrames--;
                if (gPlayerFrames <= 0) {
                    if (gAfterFall) {
                        // The next life was set up when the page opened.
                        gAfterFall = false;
                        gStage = Stage::Play;
                    } else {
                        BeginPlay();
                    }
                }
            } else if (gStage == Stage::GameOver) {
                gGameOverFrames--;
                if (gGameOverFrames <= 0) {
                    if (!gGameOverTail && PartnerStillIn()) {
                        ContinueWithPartner();
                        ShowPlayerPage(true);
                    } else if (!gGameOverTail) {
                        gGameOverTail = true;
                        gGameOverFrames = kGameOverShort;
                    } else {
                        gShownRoom = -1;
                        StartAfterGameOver(hwnd);
                    }
                }
            } else if (DemoMode()) {
                // $19B8. Joystick 1's button or F1 leaves the demo. The
                // button holds it until it is up, then start runs, which is
                // the same cold start as F1. The interrupt does not read the
                // joysticks.
                const bool fire1 = ReadPad().fire || KeyDown(VK_RCONTROL);
                if (fire1) {
                    gDemoExit = true;
                }
                if (gDemoExit) {
                    if (!fire1) {
                        RestartGame(hwnd);
                    }
                } else {
                    SetForcedStick(0x00, true);
                    Tick();
                    // lose_life with $0104 clear spends nothing and opens
                    // the options page. $09BB is 0, so the tune starts.
                    if (TakeDemoFell()) {
                        RestartGame(hwnd);
                    }
                }
            } else {
                Tick();
                // lose_life has spent the fall. A count still positive runs
                // between_rooms in this room. A negative count is game over.
                if (OutOfLives()) {
                    gShownRoom = -1;
                    ShowGameOver(hwnd);
                } else if (TakeBetweenLives()) {
                    ShowPlayerPage(true);
                } else if (TakeIdlePause()) {
                    // $1634. Nobody has touched either joystick for 32768
                    // screens, so the game pauses itself.
                    SetPaused(true);
                }
            }
        } else if (gStage == Stage::Play && !DemoMode()) {
            // The interrupt keeps running through the original's pause: the
            // idle count goes on, and once it runs out the band colors cycle.
            if (PausedScreens(3)) {
                Compose();
            }
            // pause_lockout, then fire_resumes. The current player's button
            // leaves the pause, the same as Space. Another program in front
            // keeps the keys and the pad to itself.
            if (gPauseLockout > 0) {
                gPauseLockout--;
            } else if (gameFocus) {
                int stick = 0x0F;
                bool fire = false;
                ReadPlayerStick(gBrucePlayer, stick, fire);
                if (fire) {
                    SetPaused(false);
                }
            }
        }
        LARGE_INTEGER paintStart{};
        QueryPerformanceCounter(&paintStart);
        InvalidateRect(hwnd, nullptr, FALSE);
        UpdateWindow(hwnd);
        if (gTiming.on) {
            RecordTiming(hwnd, paintStart.QuadPart);
        }
        // One Tick is one original logic frame. The raster IRQ decrements
        // $48 once per screen, and the game waits for a count of 3, so the
        // actors step every three PAL frames.
        pacer.Wait();
    }
    pacer.Stop();

    if (accel) {
        DestroyAcceleratorTable(accel);
    }
    ReleaseUi();
    StopAudio();
    ReleaseTarget();
    gFactory->Release();
    return static_cast<int>(msg.wParam);
}

void SyncStageState(SaveIO& io) {
    // Not saved: the title, the options page, the PLAYER page, and game
    // over, since saving needs play and a load always returns to play. The
    // window, the gamepads, and the timing test are not part of a game.
    io.Section("Stage");
    bool paused = gPaused;
    int lockout = gPauseLockout;
    io.Value("Paused", paused);
    io.Value("PauseLockout", lockout, 0, 255);
    if (io.Loading()) {
        gLoadedPaused = paused;
        gLoadedLockout = lockout;
    }
    io.Value("SkipOptionsTune", gSkipOptionsTune);
    io.Value("OptionsTuneHold", gOptionsTuneHold);
    io.Value("DemoSavedTwoPlayers", gSavedTwoPlayers);
    io.Value("DemoSavedHumanOpponent", gSavedHumanOpponent);
}

// ScreenSH.cpp
// Aplikacja w trayu Windows:
//   PrtScn -> zaznaczenie obszaru myszą -> zapis PNG do %USERPROFILE%\Zrzuty ekranu
//   oraz automatyczna kopia zrzutu do schowka.
//   ESC podczas zaznaczania anuluje zrzut.
//   Menu trayu: zrzut, folder ze zrzutami, Ustawienia (autostart z Windows), Zakończ.
//
// Kompilacja: patrz build.bat (MSVC, C++17). Ikona: ScreenSH.rc + ScreenSH.ico.

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <windowsx.h>
#include <shellapi.h>
#include <shlobj.h>
#include <knownfolders.h>
#include <objbase.h>
#include <gdiplus.h>

#include <algorithm>
#include <cstring>
#include <cwchar>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "msimg32.lib")
#pragma comment(lib, "advapi32.lib")

#ifndef MOD_NOREPEAT
#define MOD_NOREPEAT 0x4000
#endif

namespace {

constexpr wchar_t kAppName[]      = L"ScreenSH";
constexpr wchar_t kMutexName[]    = L"Local\\ScreenSH_SingleInstance";
constexpr wchar_t kMainClass[]    = L"ScreenSH_Main";
constexpr wchar_t kOverlayClass[] = L"ScreenSH_Overlay";
constexpr wchar_t kScreenshotsDirName[] = L"Zrzuty ekranu";

// Autostart: wpis w HKCU (nie wymaga uprawnień administratora)
constexpr wchar_t kRunKey[]         = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kAutostartValue[] = L"ScreenSH";

constexpr WORD kAppIconId = 101;  // identyfikator ikony w ScreenSH.rc

constexpr int      kHotkeyId   = 1;
constexpr UINT     kWmTray     = WM_APP + 1;
constexpr UINT_PTR kEscTimerId = 1;

constexpr UINT kMenuCapture    = 1001;
constexpr UINT kMenuOpenFolder = 1002;
constexpr UINT kMenuExit       = 1003;
constexpr UINT kMenuAutostart  = 1004;

struct AppState {
    HWND  mainWnd         = nullptr;
    HWND  overlayWnd      = nullptr;
    UINT  wmTaskbarCreated = 0;
    NOTIFYICONDATAW nid{};
    ULONG_PTR gdiplusToken = 0;
    HFONT uiFont = nullptr;

    // Wirtualny pulpit (wszystkie monitory), współrzędne w pikselach fizycznych
    int vx = 0, vy = 0, vw = 0, vh = 0;

    HDC     captureDc = nullptr;  HBITMAP captureBmp = nullptr;  // zamrożony zrzut
    HDC     backDc    = nullptr;  HBITMAP backBmp    = nullptr;  // bufor rysowania
    HDC     blackDc   = nullptr;  HBITMAP blackBmp   = nullptr;  // piksel 1x1 do przyciemnienia

    bool  dragging = false;
    POINT anchor{};
    POINT current{};
};

AppState g;

// ---------------------------------------------------------------------------
// Pomocnicze
// ---------------------------------------------------------------------------

// Aplikacja musi być świadoma DPI, inaczej na ekranach ze skalowaniem
// zrzut i zaznaczenie nie pasowałyby do pikseli. Funkcja jest ładowana
// dynamicznie, bo nie każde SDK ją deklaruje.
void EnablePerMonitorDpi() {
    using SetDpiFn = BOOL(WINAPI*)(void*);
    auto fn = reinterpret_cast<SetDpiFn>(
        GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext"));
    if (fn) {
        // -4 == DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2
        fn(reinterpret_cast<void*>(static_cast<INT_PTR>(-4)));
    }
}

// Zwraca %USERPROFILE%\Zrzuty ekranu i tworzy ten folder, jeśli go nie ma.
std::wstring GetScreenshotsDir() {
    std::wstring base;
    PWSTR profile = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile)) && profile) {
        base = profile;
        CoTaskMemFree(profile);
    }
    std::wstring dir = base + L"\\" + kScreenshotsDirName;
    SHCreateDirectoryExW(nullptr, dir.c_str(), nullptr);  // błąd "już istnieje" jest OK
    return dir;
}

// Ścieżka do bieżącego pliku .exe
std::wstring ExePath() {
    wchar_t buf[MAX_PATH * 4];
    const DWORD n = GetModuleFileNameW(nullptr, buf, ARRAYSIZE(buf));
    return std::wstring(buf, n);
}

// Ikona aplikacji z zasobów (ScreenSH.rc); tray = true -> rozmiar do trayu (16 px)
// Uwaga: nie używamy nazwy "small" - w nagłówkach Windows to makro (#define small char).
HICON LoadAppIcon(bool tray) {
    const int px = GetSystemMetrics(tray ? SM_CXSMICON : SM_CXICON);
    HICON icon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr),
                                               MAKEINTRESOURCEW(kAppIconId), IMAGE_ICON,
                                               px, px, LR_DEFAULTCOLOR | LR_SHARED));
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

// Autostart jest włączony, gdy wpis Run wskazuje obecną lokalizację programu
// (po przeniesieniu pliku wpis jest "nieaktualny" i pokazywany jako wyłączony).
bool IsAutostartEnabled() {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_QUERY_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    DWORD type = 0, bytes = 0;
    bool enabled = false;
    if (RegQueryValueExW(key, kAutostartValue, nullptr, &type, nullptr, &bytes) == ERROR_SUCCESS &&
        type == REG_SZ && bytes > 0) {
        std::vector<wchar_t> buf(bytes / sizeof(wchar_t) + 1, L'\0');
        if (RegQueryValueExW(key, kAutostartValue, nullptr, nullptr,
                             reinterpret_cast<LPBYTE>(buf.data()), &bytes) == ERROR_SUCCESS) {
            const std::wstring expected = L"\"" + ExePath() + L"\"";
            enabled = lstrcmpiW(buf.data(), expected.c_str()) == 0;
        }
    }
    RegCloseKey(key);
    return enabled;
}

bool SetAutostart(bool enable) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) {
        return false;
    }
    LONG rc = ERROR_SUCCESS;
    if (enable) {
        const std::wstring cmd = L"\"" + ExePath() + L"\"";
        rc = RegSetValueExW(key, kAutostartValue, 0, REG_SZ,
                            reinterpret_cast<const BYTE*>(cmd.c_str()),
                            static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        rc = RegDeleteValueW(key, kAutostartValue);
        if (rc == ERROR_FILE_NOT_FOUND) rc = ERROR_SUCCESS;  // już był wyłączony
    }
    RegCloseKey(key);
    return rc == ERROR_SUCCESS;
}

// Nazwa pliku z datą i godziną, np. Screenshot_2026-12-19_12-40-05-123.png
std::wstring MakeFileName() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    std::wostringstream oss;
    oss << std::setfill(L'0')
        << L"Screenshot_" << st.wYear << L'-'
        << std::setw(2) << st.wMonth << L'-'
        << std::setw(2) << st.wDay << L'_'
        << std::setw(2) << st.wHour << L'-'
        << std::setw(2) << st.wMinute << L'-'
        << std::setw(2) << st.wSecond << L'-'
        << std::setw(3) << st.wMilliseconds << L".png";
    return oss.str();
}

// ---------------------------------------------------------------------------
// Zapis PNG (GDI+) i kopia do schowka
// ---------------------------------------------------------------------------

bool GetPngEncoder(CLSID* clsid) {
    UINT count = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&count, &size) != Gdiplus::Ok || size == 0) return false;

    std::vector<BYTE> buffer(size);
    auto* codecs = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buffer.data());
    if (Gdiplus::GetImageEncoders(count, size, codecs) != Gdiplus::Ok) return false;

    for (UINT i = 0; i < count; ++i) {
        if (std::wcscmp(codecs[i].MimeType, L"image/png") == 0) {
            *clsid = codecs[i].Clsid;
            return true;
        }
    }
    return false;
}

bool SaveBitmapAsPng(HBITMAP bmp, const std::wstring& path) {
    CLSID pngClsid{};
    if (!GetPngEncoder(&pngClsid)) return false;
    Gdiplus::Bitmap image(bmp, nullptr);
    return image.Save(path.c_str(), &pngClsid, nullptr) == Gdiplus::Ok;
}

// Kopiuje bitmapę do schowka jako CF_DIB (format rozumiany przez wszystkie programy).
// Dane są w pamięci globalnej, więc zostają w schowku także po zamknięciu aplikacji.
bool CopyBitmapToClipboard(HWND owner, HBITMAP bmp, int w, int h) {
    const SIZE_T pixelBytes = static_cast<SIZE_T>(w) * 4 * static_cast<SIZE_T>(h);  // 32 bpp
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + pixelBytes);
    if (!mem) return false;

    BITMAPINFO bi{};
    bi.bmiHeader.biSize        = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth       = w;
    bi.bmiHeader.biHeight      = h;  // dodatnia wysokość = wiersze od dołu (standard CF_DIB)
    bi.bmiHeader.biPlanes      = 1;
    bi.bmiHeader.biBitCount    = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    auto* dst = static_cast<BYTE*>(GlobalLock(mem));
    if (!dst) {
        GlobalFree(mem);
        return false;
    }
    std::memcpy(dst, &bi.bmiHeader, sizeof(BITMAPINFOHEADER));

    HDC screen = GetDC(nullptr);
    const int lines = GetDIBits(screen, bmp, 0, h,
                                dst + sizeof(BITMAPINFOHEADER), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, screen);
    GlobalUnlock(mem);
    if (lines != h) {
        GlobalFree(mem);
        return false;
    }

    bool opened = false;
    for (int i = 0; i < 10 && !opened; ++i) {  // schowek bywa chwilowo zajęty przez inny program
        opened = OpenClipboard(owner) != FALSE;
        if (!opened) Sleep(30);
    }
    if (!opened) {
        GlobalFree(mem);
        return false;
    }

    EmptyClipboard();
    const bool ok = SetClipboardData(CF_DIB, mem) != nullptr;
    CloseClipboard();
    if (!ok) GlobalFree(mem);  // po sukcesie własność pamięci przechodzi na system
    return ok;
}

// ---------------------------------------------------------------------------
// Ikona w trayu i dymek z informacją
// ---------------------------------------------------------------------------

void AddTrayIcon(HWND hwnd) {
    g.nid = {};
    g.nid.cbSize           = sizeof(g.nid);
    g.nid.hWnd             = hwnd;
    g.nid.uID              = 1;
    g.nid.uFlags           = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g.nid.uCallbackMessage = kWmTray;
    g.nid.hIcon            = LoadAppIcon(true);
    lstrcpynW(g.nid.szTip, L"ScreenSH - PrtScn: zrzut obszaru", ARRAYSIZE(g.nid.szTip));
    Shell_NotifyIconW(NIM_ADD, &g.nid);
}

void ShowBalloon(const std::wstring& title, const std::wstring& text, DWORD iconFlag) {
    g.nid.uFlags = NIF_INFO;
    lstrcpynW(g.nid.szInfoTitle, title.c_str(), ARRAYSIZE(g.nid.szInfoTitle));
    lstrcpynW(g.nid.szInfo, text.c_str(), ARRAYSIZE(g.nid.szInfo));
    g.nid.dwInfoFlags = iconFlag;
    Shell_NotifyIconW(NIM_MODIFY, &g.nid);
}

// ---------------------------------------------------------------------------
// Nakładka do zaznaczania
// ---------------------------------------------------------------------------

RECT CurrentSelection() {
    RECT r{};
    r.left   = std::min(g.anchor.x, g.current.x);
    r.top    = std::min(g.anchor.y, g.current.y);
    r.right  = std::max(g.anchor.x, g.current.x);
    r.bottom = std::max(g.anchor.y, g.current.y);
    return r;
}

void FreeCaptureResources() {
    if (g.captureDc)  { DeleteDC(g.captureDc);      g.captureDc  = nullptr; }
    if (g.captureBmp) { DeleteObject(g.captureBmp); g.captureBmp = nullptr; }
    if (g.backDc)     { DeleteDC(g.backDc);         g.backDc     = nullptr; }
    if (g.backBmp)    { DeleteObject(g.backBmp);    g.backBmp    = nullptr; }
    if (g.blackDc)    { DeleteDC(g.blackDc);        g.blackDc    = nullptr; }
    if (g.blackBmp)   { DeleteObject(g.blackBmp);   g.blackBmp   = nullptr; }
    if (g.uiFont)     { DeleteObject(g.uiFont);     g.uiFont     = nullptr; }
}

// Próba przeniesienia fokusu na nakładkę, żeby działał ESC z klawiatury.
// Gdyby się nie udało, ESC i tak wykrywamy przez GetAsyncKeyState w timerze.
void ForceForeground(HWND hwnd) {
    HWND fg = GetForegroundWindow();
    DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    DWORD myThread = GetCurrentThreadId();
    const bool attached = fgThread != 0 && fgThread != myThread &&
                          AttachThreadInput(fgThread, myThread, TRUE) != FALSE;
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    SetFocus(hwnd);
    if (attached) AttachThreadInput(fgThread, myThread, FALSE);
}

void PaintOverlay(HDC hdc) {
    if (!g.backDc || !g.captureDc) return;
    HDC dc = g.backDc;

    // 1) Zamrożony zrzut przyciemniony czernią (alfa 120 z 255)
    BitBlt(dc, 0, 0, g.vw, g.vh, g.captureDc, 0, 0, SRCCOPY);
    BLENDFUNCTION bf{};
    bf.BlendOp             = AC_SRC_OVER;
    bf.SourceConstantAlpha = 120;
    AlphaBlend(dc, 0, 0, g.vw, g.vh, g.blackDc, 0, 0, 1, 1, bf);

    HGDIOBJ oldFont = g.uiFont ? SelectObject(dc, g.uiFont) : nullptr;
    SetBkMode(dc, OPAQUE);
    SetBkColor(dc, RGB(0, 0, 0));
    SetTextColor(dc, RGB(255, 255, 255));

    // 2) Zaznaczony obszar: oryginalny, jasny, z ramką i wymiarami
    if (g.dragging) {
        const RECT s = CurrentSelection();
        const int w = s.right - s.left;
        const int h = s.bottom - s.top;
        if (w > 0 && h > 0) {
            BitBlt(dc, s.left, s.top, w, h, g.captureDc, s.left, s.top, SRCCOPY);

            HPEN pen         = CreatePen(PS_SOLID, 2, RGB(0, 120, 215));
            HGDIOBJ oldPen   = SelectObject(dc, pen);
            HGDIOBJ oldBrush = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, s.left, s.top, s.right, s.bottom);
            SelectObject(dc, oldBrush);
            SelectObject(dc, oldPen);
            DeleteObject(pen);

            const std::wstring label = std::to_wstring(w) + L" x " + std::to_wstring(h);
            const int labelY = std::max<LONG>(0, s.top - 28);
            TextOutW(dc, s.left, labelY, label.c_str(), static_cast<int>(label.size()));
        }
    }

    // 3) Podpowiedź u góry ekranu
    const wchar_t hint[] = L" Przeciągnij myszą, aby zaznaczyć obszar   |   ESC = anuluj ";
    TextOutW(dc, 12, 12, hint, static_cast<int>(std::wcslen(hint)));

    if (oldFont) SelectObject(dc, oldFont);

    // 4) Gotowy obraz na ekran jednym blitem (bez migotania)
    BitBlt(hdc, 0, 0, g.vw, g.vh, dc, 0, 0, SRCCOPY);
}

// Wycina zaznaczony fragment ze zrzutu, zapisuje PNG i kopiuje do schowka.
void SaveAndCopy(const RECT& sel) {
    const int w = sel.right - sel.left;
    const int h = sel.bottom - sel.top;
    if (w <= 0 || h <= 0 || !g.captureDc) return;

    HDC screen  = GetDC(nullptr);
    HDC cropDc  = CreateCompatibleDC(screen);
    HBITMAP crop = CreateCompatibleBitmap(screen, w, h);
    if (crop) {
        HGDIOBJ oldBmp = SelectObject(cropDc, crop);
        BitBlt(cropDc, 0, 0, w, h, g.captureDc, sel.left, sel.top, SRCCOPY);
        SelectObject(cropDc, oldBmp);
    }
    DeleteDC(cropDc);
    ReleaseDC(nullptr, screen);

    if (!crop) {
        ShowBalloon(L"Błąd", L"Nie udało się utworzyć obrazu zrzutu.", NIIF_WARNING);
        return;
    }

    const std::wstring name = MakeFileName();
    const std::wstring path = GetScreenshotsDir() + L"\\" + name;
    const bool saved  = SaveBitmapAsPng(crop, path);
    const bool copied = CopyBitmapToClipboard(g.mainWnd, crop, w, h);
    DeleteObject(crop);

    if (saved) {
        std::wstring text = L"Zapisano: " + name;
        text += copied ? L"\nSkopiowano do schowka." : L"\n(nie udało się skopiować do schowka)";
        ShowBalloon(L"Zrzut ekranu zapisany", text, NIIF_INFO);
    } else {
        ShowBalloon(L"Błąd zapisu", L"Nie udało się zapisać pliku w folderze Zrzuty ekranu.",
                    NIIF_WARNING);
    }
}

// sel == nullptr oznacza anulowanie (ESC)
void CloseOverlay(const RECT* sel) {
    HWND wnd = g.overlayWnd;
    if (!wnd) return;
    g.overlayWnd = nullptr;
    g.dragging = false;
    KillTimer(wnd, kEscTimerId);
    DestroyWindow(wnd);  // zdejmuje też przechwycenie myszy
    if (sel) SaveAndCopy(*sel);
    FreeCaptureResources();
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_ERASEBKGND:
        return 1;  // całość rysujemy sami

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        PaintOverlay(hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_LBUTTONDOWN: {
        POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
        g.anchor   = pt;
        g.current  = pt;
        g.dragging = true;
        SetCapture(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_MOUSEMOVE:
        if (g.dragging) {
            g.current = POINT{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
            InvalidateRect(hwnd, nullptr, FALSE);
        }
        return 0;

    case WM_LBUTTONUP: {
        if (!g.dragging) return 0;
        g.dragging = false;
        ReleaseCapture();
        g.current = POINT{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };

        const RECT sel = CurrentSelection();
        if (sel.right - sel.left < 2 || sel.bottom - sel.top < 2) {
            // zbyt mały obszar (zwykłe kliknięcie) - nakładka zostaje
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        }
        CloseOverlay(&sel);
        return 0;
    }

    case WM_KEYDOWN:
        if (wp == VK_ESCAPE) CloseOverlay(nullptr);
        return 0;

    case WM_TIMER:
        // Awaryjnie: ESC wykryty globalnie, gdy nakładka nie ma fokusu
        if (wp == kEscTimerId && (GetAsyncKeyState(VK_ESCAPE) & 1)) CloseOverlay(nullptr);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void StartCapture() {
    if (g.overlayWnd) return;  // zaznaczanie już trwa

    g.vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    g.vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    g.vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    g.vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (g.vw <= 0 || g.vh <= 0) return;

    // 1) Zrzut całego ekranu robimy ZANIM pojawi się nakładka
    HDC screen   = GetDC(nullptr);
    g.captureDc  = CreateCompatibleDC(screen);
    g.captureBmp = CreateCompatibleBitmap(screen, g.vw, g.vh);
    g.backDc     = CreateCompatibleDC(screen);
    g.backBmp    = CreateCompatibleBitmap(screen, g.vw, g.vh);
    g.blackDc    = CreateCompatibleDC(screen);
    g.blackBmp   = CreateCompatibleBitmap(screen, 1, 1);
    if (!g.captureBmp || !g.backBmp || !g.blackBmp) {
        ReleaseDC(nullptr, screen);
        FreeCaptureResources();
        return;
    }
    SelectObject(g.captureDc, g.captureBmp);
    SelectObject(g.backDc, g.backBmp);
    SelectObject(g.blackDc, g.blackBmp);
    BitBlt(g.captureDc, 0, 0, g.vw, g.vh, screen, g.vx, g.vy, SRCCOPY | CAPTUREBLT);
    PatBlt(g.blackDc, 0, 0, 1, 1, BLACKNESS);
    ReleaseDC(nullptr, screen);

    g.uiFont = CreateFontW(22, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                           DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                           DEFAULT_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");

    // 2) Nakładka przykrywa cały wirtualny pulpit (wszystkie monitory)
    g.overlayWnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW, kOverlayClass, kAppName,
                                   WS_POPUP, g.vx, g.vy, g.vw, g.vh,
                                   nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!g.overlayWnd) {
        FreeCaptureResources();
        return;
    }

    g.dragging = false;
    (void)GetAsyncKeyState(VK_ESCAPE);  // wyzeruj ewentualne wcześniejsze naciśnięcie ESC
    ShowWindow(g.overlayWnd, SW_SHOW);
    ForceForeground(g.overlayWnd);
    SetTimer(g.overlayWnd, kEscTimerId, 30, nullptr);
    InvalidateRect(g.overlayWnd, nullptr, FALSE);
}

// ---------------------------------------------------------------------------
// Menu trayu i okno główne (ukryte)
// ---------------------------------------------------------------------------

void ShowTrayMenu(HWND hwnd) {
    HMENU menu     = CreatePopupMenu();
    HMENU settings = CreatePopupMenu();
    AppendMenuW(settings, MF_STRING | (IsAutostartEnabled() ? MF_CHECKED : MF_UNCHECKED),
                kMenuAutostart, L"Uruchamiaj po starcie systemu");

    AppendMenuW(menu, MF_STRING, kMenuCapture,    L"Zrób zrzut obszaru (PrtScn)");
    AppendMenuW(menu, MF_STRING, kMenuOpenFolder, L"Otwórz folder Zrzuty ekranu");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(settings), L"Ustawienia");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, kMenuExit,       L"Zakończ");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);  // bez tego menu nie znika po kliknięciu poza nim
    const UINT cmd = static_cast<UINT>(TrackPopupMenu(
        menu, TPM_RIGHTBUTTON | TPM_RETURNCMD, pt.x, pt.y, 0, hwnd, nullptr));
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);  // usuwa także podmenu "Ustawienia"

    switch (cmd) {
    case kMenuCapture:
        Sleep(200);  // poczekaj, aż menu zniknie z ekranu
        StartCapture();
        break;
    case kMenuOpenFolder: {
        const std::wstring dir = GetScreenshotsDir();
        ShellExecuteW(hwnd, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case kMenuAutostart: {
        const bool enable = !IsAutostartEnabled();
        if (SetAutostart(enable)) {
            ShowBalloon(L"Ustawienia",
                        enable ? L"Program będzie uruchamiany razem z Windows."
                               : L"Autostart został wyłączony.",
                        NIIF_INFO);
        } else {
            MessageBoxW(hwnd, L"Nie udało się zmienić ustawienia autostartu.",
                        kAppName, MB_ICONWARNING);
        }
        break;
    }
    case kMenuExit:
        DestroyWindow(hwnd);
        break;
    default:
        break;
    }
}

LRESULT CALLBACK MainProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g.wmTaskbarCreated && msg == g.wmTaskbarCreated) {
        AddTrayIcon(hwnd);  // Explorer został zrestartowany - przywróć ikonę
        return 0;
    }

    switch (msg) {
    case WM_HOTKEY:
        if (wp == static_cast<WPARAM>(kHotkeyId)) StartCapture();
        return 0;

    case kWmTray:
        if (LOWORD(lp) == WM_LBUTTONDBLCLK)     StartCapture();
        else if (LOWORD(lp) == WM_RBUTTONUP)    ShowTrayMenu(hwnd);
        return 0;

    case WM_DESTROY:
        Shell_NotifyIconW(NIM_DELETE, &g.nid);
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

// ---------------------------------------------------------------------------
// Punkt wejścia
// ---------------------------------------------------------------------------

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    // Tylko jedna instancja (dwie instancje rejestrowałyby PrtScn dwa razy)
    HANDLE mutex = CreateMutexW(nullptr, FALSE, kMutexName);
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"ScreenSH już działa - sprawdź ikonę przy zegarze.",
                    kAppName, MB_ICONINFORMATION);
        return 0;
    }

    EnablePerMonitorDpi();

    Gdiplus::GdiplusStartupInput gdiInput;
    if (Gdiplus::GdiplusStartup(&g.gdiplusToken, &gdiInput, nullptr) != Gdiplus::Ok) {
        MessageBoxW(nullptr, L"Nie udało się uruchomić GDI+.", kAppName, MB_ICONERROR);
        return 1;
    }

    g.wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wcMain{};
    wcMain.cbSize        = sizeof(wcMain);
    wcMain.lpfnWndProc   = MainProc;
    wcMain.hInstance     = hInst;
    wcMain.hIcon         = LoadAppIcon(false);
    wcMain.hIconSm       = LoadAppIcon(true);
    wcMain.lpszClassName = kMainClass;
    RegisterClassExW(&wcMain);

    WNDCLASSEXW wcOverlay{};
    wcOverlay.cbSize        = sizeof(wcOverlay);
    wcOverlay.lpfnWndProc   = OverlayProc;
    wcOverlay.hInstance     = hInst;
    wcOverlay.hCursor       = LoadCursorW(nullptr, IDC_CROSS);
    wcOverlay.lpszClassName = kOverlayClass;
    RegisterClassExW(&wcOverlay);

    // Ukryte okno: odbiera WM_HOTKEY (PrtScn) i zdarzenia ikony w trayu
    g.mainWnd = CreateWindowExW(0, kMainClass, kAppName, WS_OVERLAPPED,
                                0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!g.mainWnd) {
        Gdiplus::GdiplusShutdown(g.gdiplusToken);
        return 1;
    }

    AddTrayIcon(g.mainWnd);

    if (!RegisterHotKey(g.mainWnd, kHotkeyId, MOD_NOREPEAT, VK_SNAPSHOT)) {
        const DWORD err = GetLastError();
        const std::wstring text =
            L"Nie udało się zarejestrować klawisza Print Screen (kod błędu " +
            std::to_wstring(err) +
            L").\n\nNajczęstsza przyczyna: Windows przechwytuje PrtScn (np. Narzędzie wycinania). "
            L"Wyłącz opcję: Ustawienia > Ułatwienia dostępu > Klawiatura > "
            L"\"Użyj przycisku PRINT SCREEN, aby otworzyć wycinanie ekranu\". "
            L"Do tego czasu zrzut można zrobić z menu ikony w trayu (prawy przycisk).";
        MessageBoxW(nullptr, text.c_str(), kAppName, MB_ICONWARNING);
    }

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    Gdiplus::GdiplusShutdown(g.gdiplusToken);
    if (mutex) CloseHandle(mutex);
    return static_cast<int>(msg.wParam);
}

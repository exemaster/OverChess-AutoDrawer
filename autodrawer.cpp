
#define UNICODE
#define _UNICODE
#define NOMINMAX

#include <windows.h>
#include <commdlg.h>
#include <gdiplus.h>
#include <vector>
#include <string>
#include <thread>
#include <atomic>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "comdlg32.lib")

using namespace Gdiplus;

enum {
    ID_BROWSE = 101,
    ID_START,
    ID_STOP,
    ID_X,
    ID_Y,
    ID_W,
    ID_H,
    ID_THRESHOLD,
    ID_FILE,
    ID_STATUS
};

#define WM_STATUS (WM_APP + 1)

HWND mainWindow;
HWND controls[20]{};

std::wstring imagePath;
std::atomic<bool> running(false);
std::atomic<bool> stopRequested(false);

std::thread worker;
ULONG_PTR gdiplusToken;

HFONT uiFont = nullptr;
HFONT titleFont = nullptr;

struct Segment {
    int x1, y, x2;
};

struct Settings {
    int x, y, w, h, threshold;
};

HWND AddControl(
    const wchar_t* type,
    const wchar_t* text,
    DWORD style,
    int id
) {
    HWND h = CreateWindowExW(
        0,
        type,
        text,
        WS_CHILD | WS_VISIBLE | style,
        0, 0, 100, 25,
        mainWindow,
        (HMENU)(INT_PTR)id,
        GetModuleHandleW(nullptr),
        nullptr
    );

    SendMessageW(
        h, WM_SETFONT,
        (WPARAM)uiFont, TRUE
    );

    return h;
}

void Layout(HWND hwnd) {
    RECT r{};
    GetClientRect(hwnd, &r);

    int width = r.right;
    int margin = 24;
    int content = width - margin * 2;

    if (content < 280)
        content = 280;

    auto place = [](int id, int x, int y, int w, int h) {
        HWND c = GetDlgItem(mainWindow, id);
        if (c)
            MoveWindow(c, x, y, w, h, TRUE);
    };

    place(ID_FILE, margin, 92, content - 120, 32);
    place(ID_BROWSE, width - margin - 108, 92, 108, 32);

    int col = (content - 16) / 2;

    place(ID_X, margin, 178, col, 27);
    place(ID_Y, margin + col + 16, 178, col, 27);

    place(ID_W, margin, 235, col, 27);
    place(ID_H, margin + col + 16, 235, col, 27);

    place(ID_THRESHOLD, margin, 292, content, 27);

    place(ID_START, margin, 365, col, 42);
    place(ID_STOP, margin + col + 16, 365, col, 42);

    place(ID_STATUS, margin, 430, content, 30);
}

int GetNumber(int id, int fallback) {
    wchar_t buffer[64]{};

    GetWindowTextW(
        GetDlgItem(mainWindow, id),
        buffer, 64
    );

    try {
        return std::stoi(buffer);
    }
    catch (...) {
        return fallback;
    }
}

void SetStatus(int code) {
    PostMessageW(mainWindow, WM_STATUS, code, 0);
}

LONG AbsX(int x) {
    int sw = GetSystemMetrics(SM_CXSCREEN);

    return LONG(
        std::clamp(x, 0, sw - 1) * 65535LL /
        std::max(1, sw - 1)
    );
}

LONG AbsY(int y) {
    int sh = GetSystemMetrics(SM_CYSCREEN);

    return LONG(
        std::clamp(y, 0, sh - 1) * 65535LL /
        std::max(1, sh - 1)
    );
}

INPUT MakeMouse(DWORD flags, int x, int y) {
    INPUT input{};
    input.type = INPUT_MOUSE;

    input.mi.dx = AbsX(x);
    input.mi.dy = AbsY(y);

    input.mi.dwFlags =
        flags | MOUSEEVENTF_ABSOLUTE;

    return input;
}

bool BuildImage(
    const std::wstring& path,
    const Settings& cfg,
    std::vector<Segment>& segments
) {
    Bitmap source(path.c_str());

    if (source.GetLastStatus() != Ok)
        return false;

    Bitmap bitmap(
        cfg.w,
        cfg.h,
        PixelFormat32bppARGB
    );

    Graphics graphics(&bitmap);

    graphics.SetInterpolationMode(
        InterpolationModeHighQualityBicubic
    );

    graphics.DrawImage(
        &source,
        0, 0,
        cfg.w, cfg.h
    );

    Rect rect(0, 0, cfg.w, cfg.h);
    BitmapData data{};

    if (bitmap.LockBits(
        &rect,
        ImageLockModeRead,
        PixelFormat32bppARGB,
        &data
    ) != Ok)
        return false;

    std::vector<unsigned char> gray(
        cfg.w * cfg.h
    );

    for (int y = 0; y < cfg.h; ++y) {
        if (stopRequested) {
            bitmap.UnlockBits(&data);
            return false;
        }

        BYTE* row =
            (BYTE*)data.Scan0 + y * data.Stride;

        for (int x = 0; x < cfg.w; ++x) {
            BYTE* p = row + x * 4;

            gray[y * cfg.w + x] =
                BYTE(
                    (p[2] * 77 +
                     p[1] * 150 +
                     p[0] * 29) >> 8
                );
        }
    }

    bitmap.UnlockBits(&data);

    segments.clear();

    // Sobel edge detection.
    for (int y = 1; y < cfg.h - 1; ++y) {
        if (stopRequested)
            return false;

        int runStart = -1;

        for (int x = 1; x < cfg.w - 1; ++x) {
            int a = gray[(y - 1) * cfg.w + x - 1];
            int b = gray[(y - 1) * cfg.w + x];
            int c = gray[(y - 1) * cfg.w + x + 1];

            int d = gray[y * cfg.w + x - 1];
            int f = gray[y * cfg.w + x + 1];

            int g = gray[(y + 1) * cfg.w + x - 1];
            int h = gray[(y + 1) * cfg.w + x];
            int i = gray[(y + 1) * cfg.w + x + 1];

            int gx = -a + c - 2*d + 2*f - g + i;
            int gy = -a - 2*b - c + g + 2*h + i;

            bool edge =
                std::abs(gx) + std::abs(gy)
                >= cfg.threshold * 4;

            if (edge && runStart < 0)
                runStart = x;

            if ((!edge || x == cfg.w - 2)
                && runStart >= 0) {

                int end = edge ? x : x - 1;

                if (end > runStart) {
                    segments.push_back({
                        runStart, y, end
                    });
                }

                runStart = -1;
            }
        }
    }

    return !segments.empty();
}

void DrawImage(Settings cfg, std::wstring path) {
    std::vector<Segment> segments;

    SetStatus(1);

    if (!BuildImage(path, cfg, segments)) {
        running = false;
        SetStatus(stopRequested ? 4 : 5);
        return;
    }

    if (stopRequested) {
        running = false;
        SetStatus(4);
        return;
    }

    SetStatus(2);

    // Time to switch to the game.
    for (int i = 0; i < 20; ++i) {
        if (stopRequested)
            break;

        Sleep(100);
    }

    if (!stopRequested) {
        for (const auto& s : segments) {
            if (stopRequested)
                break;

            int x1 = cfg.x + s.x1;
            int x2 = cfg.x + s.x2;
            int y = cfg.y + s.y;

            INPUT events[4]{};

            events[0] = MakeMouse(
                MOUSEEVENTF_MOVE, x1, y
            );

            events[1] = MakeMouse(
                MOUSEEVENTF_LEFTDOWN, x1, y
            );

            events[2] = MakeMouse(
                MOUSEEVENTF_MOVE, x2, y
            );

            events[3] = MakeMouse(
                MOUSEEVENTF_LEFTUP, x2, y
            );

            SendInput(
                4, events, sizeof(INPUT)
            );
        }
    }

    INPUT release{};
    release.type = INPUT_MOUSE;
    release.mi.dwFlags = MOUSEEVENTF_LEFTUP;

    SendInput(1, &release, sizeof(INPUT));

    running = false;

    SetStatus(stopRequested ? 4 : 3);
}

void StartDrawing() {
    if (running)
        return;

    if (imagePath.empty()) {
        SetStatus(5);
        return;
    }

    Settings cfg{
        GetNumber(ID_X, 245),
        GetNumber(ID_Y, 116),
        GetNumber(ID_W, 1428),
        GetNumber(ID_H, 857),
        GetNumber(ID_THRESHOLD, 70)
    };

    if (
        cfg.x < 0 || cfg.y < 0 ||
        cfg.w < 20 || cfg.h < 20 ||
        cfg.x + cfg.w > GetSystemMetrics(SM_CXSCREEN) ||
        cfg.y + cfg.h > GetSystemMetrics(SM_CYSCREEN) ||
        cfg.threshold < 1 || cfg.threshold > 255
    ) {
        SetStatus(5);
        return;
    }

    if (worker.joinable())
        worker.join();

    stopRequested = false;
    running = true;

    worker = std::thread(
        DrawImage, cfg, imagePath
    );
}

void StopDrawing() {
    if (!running)
        return;

    stopRequested = true;
    SetStatus(4);
}

void BrowseImage() {
    wchar_t filename[MAX_PATH]{};

    OPENFILENAMEW ofn{};

    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = mainWindow;

    ofn.lpstrFilter =
        L"Image files\0*.png;*.jpg;*.jpeg;*.bmp\0"
        L"All files\0*.*\0";

    ofn.lpstrFile = filename;
    ofn.nMaxFile = MAX_PATH;

    ofn.Flags =
        OFN_FILEMUSTEXIST |
        OFN_PATHMUSTEXIST;

    if (GetOpenFileNameW(&ofn)) {
        imagePath = filename;

        SetWindowTextW(
            GetDlgItem(mainWindow, ID_FILE),
            imagePath.c_str()
        );

        SetStatus(0);
    }
}

void SetFont(HWND hwnd, HFONT font) {
    SendMessageW(
        hwnd,
        WM_SETFONT,
        (WPARAM)font,
        TRUE
    );
}

LRESULT CALLBACK WindowProc(
    HWND hwnd,
    UINT msg,
    WPARAM wp,
    LPARAM lp
) {
    switch (msg) {

    case WM_CREATE: {
        mainWindow = hwnd;

        uiFont = CreateFontW(
            16, 0, 0, 0,
            FW_NORMAL,
            FALSE, FALSE, FALSE,
            DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,
            DEFAULT_PITCH,
            L"Segoe UI"
        );

        titleFont = CreateFontW(
            25, 0, 0, 0,
            FW_SEMIBOLD,
            FALSE, FALSE, FALSE,
            DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,
            DEFAULT_PITCH,
            L"Segoe UI"
        );

        HWND title = AddControl(
            L"STATIC",
            L"OverChess AutoDrawer",
            0, 0
        );

        SetFont(title, titleFont);
        SetWindowPos(
            title, nullptr, 24, 20, 430, 36,
            SWP_NOZORDER
        );

        HWND subtitle = AddControl(
            L"STATIC",
            L"Image to drawing automation",
            0, 0
        );

        SetWindowPos(
            subtitle, nullptr, 25, 57, 400, 22,
            SWP_NOZORDER
        );

        AddControl(
            L"STATIC",
            L"IMAGE",
            0, 0
        );

        HWND imageLabel = GetDlgItem(hwnd, 0);

        SetWindowPos(
            imageLabel, nullptr, 24, 76, 100, 18,
            SWP_NOZORDER
        );

        AddControl(
            L"EDIT",
            L"No image selected",
            WS_BORDER | ES_AUTOHSCROLL | ES_READONLY,
            ID_FILE
        );

        AddControl(
            L"BUTTON",
            L"Browse...",
            BS_PUSHBUTTON,
            ID_BROWSE
        );

        HWND settings = AddControl(
            L"STATIC",
            L"CANVAS SETTINGS",
            0, 0
        );

        SetWindowPos(
            settings, nullptr, 24, 137, 250, 22,
            SWP_NOZORDER
        );

        AddControl(
            L"STATIC", L"Left (X)",
            0, 0
        );

        HWND lx = GetDlgItem(hwnd, 0);
        SetWindowPos(
            lx, nullptr, 24, 157, 100, 20,
            SWP_NOZORDER
        );

        AddControl(
            L"EDIT", L"245",
            WS_BORDER | ES_NUMBER,
            ID_X
        );

        AddControl(
            L"STATIC", L"Top (Y)",
            0, 0
        );

        HWND ly = GetDlgItem(hwnd, 0);
        SetWindowPos(
            ly, nullptr, 250, 157, 100, 20,
            SWP_NOZORDER
        );

        AddControl(
            L"EDIT", L"116",
            WS_BORDER | ES_NUMBER,
            ID_Y
        );

        AddControl(
            L"STATIC", L"Canvas width",
            0, 0
        );

        HWND lw = GetDlgItem(hwnd, 0);
        SetWindowPos(
            lw, nullptr, 24, 214, 150, 20,
            SWP_NOZORDER
        );

        AddControl(
            L"EDIT", L"1428",
            WS_BORDER | ES_NUMBER,
            ID_W
        );

        AddControl(
            L"STATIC", L"Canvas height",
            0, 0
        );

        HWND lh = GetDlgItem(hwnd, 0);
        SetWindowPos(
            lh, nullptr, 250, 214, 150, 20,
            SWP_NOZORDER
        );

        AddControl(
            L"EDIT", L"857",
            WS_BORDER | ES_NUMBER,
            ID_H
        );

        AddControl(
            L"STATIC",
            L"DETAIL LEVEL (1 = more detail, 255 = less detail)",
            0, 0
        );

        HWND lt = GetDlgItem(hwnd, 0);
        SetWindowPos(
            lt, nullptr, 24, 270, 430, 20,
            SWP_NOZORDER
        );

        AddControl(
            L"EDIT", L"70",
            WS_BORDER | ES_NUMBER,
            ID_THRESHOLD
        );

        AddControl(
            L"BUTTON", L"Start Drawing",
            BS_PUSHBUTTON,
            ID_START
        );

        AddControl(
            L"BUTTON", L"Stop",
            BS_PUSHBUTTON,
            ID_STOP
        );

        AddControl(
            L"STATIC", L"Ready",
            0, ID_STATUS
        );

        RegisterHotKey(hwnd, 1, 0, VK_F6);
        RegisterHotKey(hwnd, 2, 0, VK_F7);

        Layout(hwnd);
        break;
    }

    case WM_SIZE:
        Layout(hwnd);
        break;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_BROWSE:
            BrowseImage();
            break;

        case ID_START:
            StartDrawing();
            break;

        case ID_STOP:
            StopDrawing();
            break;
        }
        break;

    case WM_HOTKEY:
        if (wp == 1)
            StartDrawing();

        if (wp == 2)
            StopDrawing();

        break;

    case WM_STATUS:
        switch (wp) {
        case 0:
            SetWindowTextW(
                GetDlgItem(hwnd, ID_STATUS),
                L"Image loaded successfully"
            );
            break;

        case 1:
            SetWindowTextW(
                GetDlgItem(hwnd, ID_STATUS),
                L"Processing image..."
            );
            break;

        case 2:
            SetWindowTextW(
                GetDlgItem(hwnd, ID_STATUS),
                L"Drawing... Switch to OverChess!"
            );
            break;

        case 3:
            SetWindowTextW(
                GetDlgItem(hwnd, ID_STATUS),
                L"Drawing completed!"
            );
            break;

        case 4:
            SetWindowTextW(
                GetDlgItem(hwnd, ID_STATUS),
                L"Drawing stopped"
            );
            break;

        case 5:
            SetWindowTextW(
                GetDlgItem(hwnd, ID_STATUS),
                L"Error: Check image and settings"
            );
            break;
        }
        break;

    case WM_GETMINMAXINFO: {
        auto mmi = (MINMAXINFO*)lp;
        mmi->ptMinTrackSize.x = 390;
        mmi->ptMinTrackSize.y = 510;
        break;
    }

    case WM_DESTROY:
        stopRequested = true;

        if (worker.joinable())
            worker.join();

        UnregisterHotKey(hwnd, 1);
        UnregisterHotKey(hwnd, 2);

        DeleteObject(uiFont);
        DeleteObject(titleFont);

        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(
            hwnd, msg, wp, lp
        );
    }

    return 0;
}

int WINAPI WinMain(
    HINSTANCE instance,
    HINSTANCE,
    LPSTR,
    int show
) {
    SetProcessDPIAware();

    GdiplusStartupInput input;

    if (GdiplusStartup(
        &gdiplusToken,
        &input,
        nullptr
    ) != Ok)
        return 1;

    const wchar_t CLASS_NAME[] =
        L"OverChessAutoDrawer";

    WNDCLASSW wc{};

    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.lpszClassName = CLASS_NAME;
    wc.hCursor = LoadCursorW(
        nullptr, IDC_ARROW
    );
    wc.hbrBackground =
        (HBRUSH)(COLOR_WINDOW + 1);

    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0,
        CLASS_NAME,
        L"OverChess AutoDrawer",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        520,
        550,
        nullptr,
        nullptr,
        instance,
        nullptr
    );

    if (!hwnd) {
        GdiplusShutdown(gdiplusToken);
        return 1;
    }

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg{};

    while (GetMessageW(
        &msg, nullptr, 0, 0
    ) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdiplusToken);

    return 0;
}

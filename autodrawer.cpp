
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

#define ID_FILE 101
#define ID_BROWSE 102
#define ID_START 103
#define ID_STOP 104
#define ID_X 105
#define ID_Y 106
#define ID_W 107
#define ID_H 108
#define ID_THRESHOLD 109
#define ID_STATUS 110
#define ID_PROGRESS 111

#define WM_STATUS (WM_APP + 1)

HWND mainWindow;
HWND statusLabel;
HWND progressLabel;

std::wstring imagePath;

std::atomic<bool> running(false);
std::atomic<bool> stopRequested(false);

std::thread worker;
ULONG_PTR gdiplusToken;

HFONT fontNormal;
HFONT fontTitle;

struct Segment {
    int x1, y, x2;
};

struct Settings {
    int x, y, w, h, threshold;
};

void Status(const wchar_t* text) {
    wchar_t* copy = _wcsdup(text);
    PostMessageW(mainWindow, WM_STATUS, 0,
                 (LPARAM)copy);
}

void Progress(int value) {
    PostMessageW(mainWindow, WM_STATUS, 1, value);
}

HWND Add(
    const wchar_t* type,
    const wchar_t* text,
    DWORD style,
    int id
) {
    HWND h = CreateWindowExW(
        0, type, text,
        WS_CHILD | WS_VISIBLE | style,
        0, 0, 100, 25,
        mainWindow,
        (HMENU)(INT_PTR)id,
        GetModuleHandleW(nullptr),
        nullptr
    );

    SendMessageW(h, WM_SETFONT,
                 (WPARAM)fontNormal, TRUE);
    return h;
}

int Number(int id, int fallback) {
    wchar_t b[64]{};
    GetWindowTextW(
        GetDlgItem(mainWindow, id), b, 64
    );

    try {
        return std::stoi(b);
    }
    catch (...) {
        return fallback;
    }
}

void Layout(HWND hwnd) {
    RECT r{};
    GetClientRect(hwnd, &r);

    int w = r.right;
    int m = 24;
    int c = w - m * 2;
    int half = (c - 16) / 2;

    auto move = [&](int id, int x, int y,
                    int width, int height) {
        HWND h = GetDlgItem(hwnd, id);
        if (h)
            MoveWindow(h, x, y, width, height, TRUE);
    };

    move(ID_FILE, m, 95, c - 115, 32);
    move(ID_BROWSE, w - m - 105, 95, 105, 32);

    move(ID_X, m, 180, half, 28);
    move(ID_Y, m + half + 16, 180, half, 28);

    move(ID_W, m, 245, half, 28);
    move(ID_H, m + half + 16, 245, half, 28);

    move(ID_THRESHOLD, m, 310, c, 28);

    move(ID_START, m, 385, half, 44);
    move(ID_STOP, m + half + 16, 385, half, 44);

    move(ID_STATUS, m, 450, c, 25);
    move(ID_PROGRESS, m, 480, c, 25);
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

INPUT Mouse(DWORD flags, int x, int y) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = AbsX(x);
    in.mi.dy = AbsY(y);
    in.mi.dwFlags =
        flags | MOUSEEVENTF_ABSOLUTE;
    return in;
}

// Image processing: Sobel edge detection.
// Every detected run, including single pixels, is preserved.
bool BuildImage(
    const std::wstring& path,
    const Settings& cfg,
    std::vector<Segment>& segments
) {
    Bitmap source(path.c_str());

    if (source.GetLastStatus() != Ok)
        return false;

    Bitmap bitmap(
        cfg.w, cfg.h, PixelFormat32bppARGB
    );

    Graphics graphics(&bitmap);

    graphics.SetInterpolationMode(
        InterpolationModeHighQualityBicubic
    );

    graphics.DrawImage(
        &source, 0, 0, cfg.w, cfg.h
    );

    Rect rect(0, 0, cfg.w, cfg.h);
    BitmapData data{};

    if (bitmap.LockBits(
        &rect, ImageLockModeRead,
        PixelFormat32bppARGB, &data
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
                BYTE((p[2] * 77 +
                      p[1] * 150 +
                      p[0] * 29) >> 8);
        }
    }

    bitmap.UnlockBits(&data);

    segments.clear();

    for (int y = 1; y < cfg.h - 1; ++y) {
        if (stopRequested)
            return false;

        int start = -1;

        for (int x = 1; x < cfg.w - 1; ++x) {
            int a = gray[(y-1)*cfg.w+x-1];
            int b = gray[(y-1)*cfg.w+x];
            int c = gray[(y-1)*cfg.w+x+1];

            int d = gray[y*cfg.w+x-1];
            int f = gray[y*cfg.w+x+1];

            int g = gray[(y+1)*cfg.w+x-1];
            int h = gray[(y+1)*cfg.w+x];
            int i = gray[(y+1)*cfg.w+x+1];

            int gx = -a+c-2*d+2*f-g+i;
            int gy = -a-2*b-c+g+2*h+i;

            bool edge =
                std::abs(gx)+std::abs(gy)
                >= cfg.threshold * 4;

            if (edge && start < 0)
                start = x;

            if ((!edge || x == cfg.w-2)
                && start >= 0) {

                int end = edge ? x : x-1;

                // Keep even one-pixel segments.
                if (end >= start) {
                    segments.push_back({
                        start, y, end
                    });
                }

                start = -1;
            }
        }
    }

    return !segments.empty();
}

void Draw(Settings cfg, std::wstring path) {
    std::vector<Segment> segments;

    Status(L"Processing image...");

    if (!BuildImage(path, cfg, segments)) {
        running = false;
        Status(stopRequested
            ? L"Stopped"
            : L"Image processing failed");
        return;
    }

    if (stopRequested) {
        running = false;
        Status(L"Stopped");
        return;
    }

    Status(L"Switch to OverChess! Starting in 2 seconds...");

    for (int i = 0; i < 20; ++i) {
        if (stopRequested)
            break;
        Sleep(100);
    }

    size_t total = segments.size();

    for (size_t n = 0; n < total; ++n) {
        if (stopRequested)
            break;

        const auto& s = segments[n];

        int x1 = cfg.x + s.x1;
        int x2 = cfg.x + s.x2;
        int y = cfg.y + s.y;

        INPUT events[4]{};

        events[0] = Mouse(
            MOUSEEVENTF_MOVE, x1, y
        );

        events[1] = Mouse(
            MOUSEEVENTF_LEFTDOWN, x1, y
        );

        events[2] = Mouse(
            MOUSEEVENTF_MOVE, x2, y
        );

        events[3] = Mouse(
            MOUSEEVENTF_LEFTUP, x2, y
        );

        UINT sent = SendInput(
            4, events, sizeof(INPUT)
        );

        if (sent != 4) {
            stopRequested = true;
            Status(L"Input error. Drawing stopped.");
            break;
        }

        if (n % 100 == 0) {
            Progress(int(
                (n + 1) * 100 / total
            ));
        }
    }

    INPUT release{};
    release.type = INPUT_MOUSE;
    release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &release, sizeof(INPUT));

    running = false;

    Status(stopRequested
        ? L"Drawing stopped"
        : L"Drawing completed!");

    Progress(100);
}

void Start() {
    if (running)
        return;

    if (imagePath.empty()) {
        Status(L"Please select an image first.");
        return;
    }

    Settings cfg{
        Number(ID_X, 245),
        Number(ID_Y, 116),
        Number(ID_W, 1428),
        Number(ID_H, 857),
        Number(ID_THRESHOLD, 20)
    };

    if (
        cfg.x < 0 || cfg.y < 0 ||
        cfg.w < 20 || cfg.h < 20 ||
        cfg.x + cfg.w > GetSystemMetrics(SM_CXSCREEN) ||
        cfg.y + cfg.h > GetSystemMetrics(SM_CYSCREEN) ||
        cfg.threshold < 1 || cfg.threshold > 255
    ) {
        Status(L"Invalid canvas settings.");
        return;
    }

    if (worker.joinable())
        worker.join();

    stopRequested = false;
    running = true;

    Progress(0);

    worker = std::thread(
        Draw, cfg, imagePath
    );
}

void Stop() {
    if (!running)
        return;

    stopRequested = true;
    Status(L"Stopping...");
}

void Browse() {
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

        Status(L"Image loaded successfully.");
    }
}

LRESULT CALLBACK WindowProc(
    HWND hwnd, UINT msg,
    WPARAM wp, LPARAM lp
) {
    switch (msg) {

    case WM_CREATE: {
        mainWindow = hwnd;

        fontNormal = CreateFontW(
            16, 0, 0, 0, FW_NORMAL,
            FALSE, FALSE, FALSE,
            DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,
            DEFAULT_PITCH,
            L"Segoe UI"
        );

        fontTitle = CreateFontW(
            25, 0, 0, 0, FW_SEMIBOLD,
            FALSE, FALSE, FALSE,
            DEFAULT_CHARSET,
            OUT_DEFAULT_PRECIS,
            CLIP_DEFAULT_PRECIS,
            CLEARTYPE_QUALITY,
            DEFAULT_PITCH,
            L"Segoe UI"
        );

        HWND title = Add(
            L"STATIC",
            L"OverChess AutoDrawer",
            0, 200
        );

        SendMessageW(
            title, WM_SETFONT,
            (WPARAM)fontTitle, TRUE
        );

        SetWindowPos(
            title, nullptr, 24, 20, 430, 38,
            SWP_NOZORDER
        );

        HWND subtitle = Add(
            L"STATIC",
            L"Image drawing automation",
            0, 201
        );

        SetWindowPos(
            subtitle, nullptr, 25, 58, 400, 22,
            SWP_NOZORDER
        );

        HWND label = Add(
            L"STATIC", L"IMAGE",
            0, 202
        );

        SetWindowPos(
            label, nullptr, 24, 75, 100, 20,
            SWP_NOZORDER
        );

        Add(
            L"EDIT", L"No image selected",
            WS_BORDER | ES_READONLY | ES_AUTOHSCROLL,
            ID_FILE
        );

        Add(
            L"BUTTON", L"Browse...",
            BS_PUSHBUTTON, ID_BROWSE
        );

        label = Add(
            L"STATIC", L"CANVAS SETTINGS",
            0, 203
        );

        SetWindowPos(
            label, nullptr, 24, 140, 250, 22,
            SWP_NOZORDER
        );

        auto field = [&](const wchar_t* name,
                         const wchar_t* value,
                         int id, int x, int y) {
            HWND l = Add(
                L"STATIC", name, 0, 300 + id
            );

            SetWindowPos(
                l, nullptr, x, y, 150, 20,
                SWP_NOZORDER
            );

            Add(
                L"EDIT", value,
                WS_BORDER | ES_NUMBER,
                id
            );
        };

        field(L"Left (X)", L"245", ID_X, 24, 160);
        field(L"Top (Y)", L"116", ID_Y, 250, 160);
        field(L"Canvas width", L"1428", ID_W, 24, 225);
        field(L"Canvas height", L"857", ID_H, 250, 225);

        label = Add(
            L"STATIC",
            L"DETAIL THRESHOLD (Lower = More Details)",
            0, 204
        );

        SetWindowPos(
            label, nullptr, 24, 285, 430, 22,
            SWP_NOZORDER
        );

        Add(
            L"EDIT", L"20",
            WS_BORDER | ES_NUMBER,
            ID_THRESHOLD
        );

        Add(
            L"BUTTON", L"Start Drawing (F6)",
            BS_PUSHBUTTON, ID_START
        );

        Add(
            L"BUTTON", L"Stop (F7)",
            BS_PUSHBUTTON, ID_STOP
        );

        Add(
            L"STATIC", L"Ready",
            0, ID_STATUS
        );

        Add(
            L"STATIC", L"Progress: 0%",
            0, ID_PROGRESS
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
        case ID_BROWSE: Browse(); break;
        case ID_START: Start(); break;
        case ID_STOP: Stop(); break;
        }
        break;

    case WM_HOTKEY:
        if (wp == 1) Start();
        if (wp == 2) Stop();
        break;

    case WM_STATUS:
        if (wp == 0) {
            wchar_t* text = (wchar_t*)lp;

            if (text) {
                SetWindowTextW(
                    GetDlgItem(hwnd, ID_STATUS),
                    text
                );
                free(text);
            }
        }
        else {
            wchar_t text[64];

            swprintf_s(
                text, L"Progress: %d%%",
                (int)lp
            );

            SetWindowTextW(
                GetDlgItem(hwnd, ID_PROGRESS),
                text
            );
        }
        break;

    case WM_GETMINMAXINFO: {
        auto m = (MINMAXINFO*)lp;
        m->ptMinTrackSize.x = 410;
        m->ptMinTrackSize.y = 560;
        break;
    }

    case WM_DESTROY:
        stopRequested = true;

        if (worker.joinable())
            worker.join();

        UnregisterHotKey(hwnd, 1);
        UnregisterHotKey(hwnd, 2);

        DeleteObject(fontNormal);
        DeleteObject(fontTitle);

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
        &gdiplusToken, &input, nullptr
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
        (HBRUSH)(COLOR_BTNFACE + 1);

    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0,
        CLASS_NAME,
        L"OverChess AutoDrawer",
        WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        520,
        560,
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

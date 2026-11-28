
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

using namespace Gdiplus;

const int ID_LOAD = 101;
const int ID_START = 102;
const int ID_STOP = 103;
const int ID_X = 104;
const int ID_Y = 105;
const int ID_W = 106;
const int ID_H = 107;
const int ID_THRESHOLD = 108;

HWND mainWindow, statusLabel;
std::wstring imagePath;
std::atomic<bool> running(false);
std::atomic<bool> stopRequested(false);
ULONG_PTR gdiplusToken;

struct Segment {
    int x1, y, x2;
};

std::vector<Segment> segments;

HWND AddControl(
    const wchar_t* type,
    const wchar_t* text,
    DWORD style,
    int id, int x, int y, int w, int h
) {
    return CreateWindowW(
        type, text, WS_CHILD | WS_VISIBLE | style,
        x, y, w, h, mainWindow,
        (HMENU)(INT_PTR)id,
        GetModuleHandleW(nullptr), nullptr
    );
}

int GetNumber(int id, int fallback) {
    wchar_t buffer[64];
    GetWindowTextW(
        GetDlgItem(mainWindow, id), buffer, 64
    );
    try {
        return std::stoi(buffer);
    }
    catch (...) {
        return fallback;
    }
}

void SetStatus(const wchar_t* text) {
    SetWindowTextW(statusLabel, text);
}

// Перевод координат экрана в абсолютные координаты Windows.
LONG AbsoluteX(int x) {
    int sw = GetSystemMetrics(SM_CXSCREEN);
    return LONG(std::clamp(x, 0, sw - 1) * 65535LL /
                std::max(1, sw - 1));
}

LONG AbsoluteY(int y) {
    int sh = GetSystemMetrics(SM_CYSCREEN);
    return LONG(std::clamp(y, 0, sh - 1) * 65535LL /
                std::max(1, sh - 1));
}

INPUT MouseInput(DWORD flags, int x, int y) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = AbsoluteX(x);
    in.mi.dy = AbsoluteY(y);
    in.mi.dwFlags = flags | MOUSEEVENTF_ABSOLUTE;
    return in;
}

// Обработка изображения и поиск контуров алгоритмом Sobel.
bool BuildImage() {
    Bitmap source(imagePath.c_str());

    if (source.GetLastStatus() != Ok)
        return false;

    int W = GetNumber(ID_W, 1428);
    int H = GetNumber(ID_H, 857);
    int threshold = GetNumber(ID_THRESHOLD, 70);

    if (W < 20 || H < 20 || W > 1920 || H > 1080)
        return false;

    Bitmap bitmap(W, H, PixelFormat32bppARGB);

    Graphics graphics(&bitmap);
    graphics.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    graphics.DrawImage(&source, 0, 0, W, H);

    Rect rect(0, 0, W, H);
    BitmapData data{};

    if (bitmap.LockBits(
        &rect, ImageLockModeRead,
        PixelFormat32bppARGB, &data
    ) != Ok)
        return false;

    std::vector<unsigned char> gray(W * H);

    for (int y = 0; y < H; ++y) {
        BYTE* row = (BYTE*)data.Scan0 + y * data.Stride;

        for (int x = 0; x < W; ++x) {
            BYTE* p = row + x * 4;
            gray[y * W + x] = BYTE(
                (p[2] * 77 + p[1] * 150 + p[0] * 29) >> 8
            );
        }
    }

    bitmap.UnlockBits(&data);

    segments.clear();

    // Sobel: обнаружение границ с сохранением мелких деталей.
    for (int y = 1; y < H - 1; ++y) {
        if (stopRequested) return false;

        int runStart = -1;

        for (int x = 1; x < W - 1; ++x) {
            int a = gray[(y - 1) * W + x - 1];
            int b = gray[(y - 1) * W + x];
            int c = gray[(y - 1) * W + x + 1];

            int d = gray[y * W + x - 1];
            int f = gray[y * W + x + 1];

            int g = gray[(y + 1) * W + x - 1];
            int h = gray[(y + 1) * W + x];
            int i = gray[(y + 1) * W + x + 1];

            int gx = -a + c - 2*d + 2*f - g + i;
            int gy = -a - 2*b - c + g + 2*h + i;

            bool edge =
                (std::abs(gx) + std::abs(gy)) >= threshold * 4;

            if (edge && runStart < 0)
                runStart = x;

            if ((!edge || x == W - 2) && runStart >= 0) {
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

void DrawImage() {
    int ox = GetNumber(ID_X, 245);
    int oy = GetNumber(ID_Y, 116);

    running = true;
    stopRequested = false;

    SetStatus(L"Подготовка изображения...");

    if (!BuildImage()) {
        running = false;
        SetStatus(L"Не удалось обработать изображение.");
        return;
    }

    SetStatus(L"Рисование... Переключитесь в игру!");

    // Даём время переключиться в OverChess.
    Sleep(2000);

    for (const auto& s : segments) {
        if (stopRequested) break;

        INPUT events[4]{};

        events[0] = MouseInput(
            MOUSEEVENTF_MOVE,
            ox + s.x1, oy + s.y
        );

        events[1] = MouseInput(
            MOUSEEVENTF_LEFTDOWN,
            ox + s.x1, oy + s.y
        );

        events[2] = MouseInput(
            MOUSEEVENTF_MOVE,
            ox + s.x2, oy + s.y
        );

        events[3] = MouseInput(
            MOUSEEVENTF_LEFTUP,
            ox + s.x2, oy + s.y
        );

        SendInput(4, events, sizeof(INPUT));
    }

    // На случай остановки во время удержания кнопки.
    INPUT release{};
    release.type = INPUT_MOUSE;
    release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
    SendInput(1, &release, sizeof(INPUT));

    running = false;

    if (stopRequested)
        SetStatus(L"Остановлено.");
    else
        SetStatus(L"Рисование завершено!");
}

void StartDrawing() {
    if (running) return;

    if (imagePath.empty()) {
        SetStatus(L"Сначала выберите изображение.");
        return;
    }

    stopRequested = false;

    std::thread(DrawImage).detach();
}

void StopDrawing() {
    stopRequested = true;
    SetStatus(L"Остановка...");
}

void LoadImage() {
    wchar_t filename[MAX_PATH]{};

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = mainWindow;
    ofn.lpstrFilter =
        L"Images\0*.png;*.jpg;*.jpeg;*.bmp\0All files\0*.*\0";
    ofn.lpstrFile = filename;
    ofn.nMaxFile = MAX_PATH;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (GetOpenFileNameW(&ofn)) {
        imagePath = filename;
        SetStatus(L"Изображение загружено.");
    }
}

LRESULT CALLBACK WindowProc(
    HWND hwnd, UINT msg, WPARAM wp, LPARAM lp
) {
    switch (msg) {
    case WM_CREATE:
        mainWindow = hwnd;

        AddControl(
            L"BUTTON", L"Загрузить изображение",
            BS_PUSHBUTTON, ID_LOAD, 20, 15, 220, 32
        );

        AddControl(L"STATIC", L"X:", 0, 0, 20, 65, 20, 22);
        AddControl(L"EDIT", L"245", WS_BORDER | ES_NUMBER,
                   ID_X, 45, 62, 70, 25);

        AddControl(L"STATIC", L"Y:", 0, 0, 130, 65, 20, 22);
        AddControl(L"EDIT", L"116", WS_BORDER | ES_NUMBER,
                   ID_Y, 155, 62, 70, 25);

        AddControl(L"STATIC", L"Ширина:", 0, 0, 20, 105, 65, 22);
        AddControl(L"EDIT", L"1428", WS_BORDER | ES_NUMBER,
                   ID_W, 90, 102, 80, 25);

        AddControl(L"STATIC", L"Высота:", 0, 0, 190, 105, 60, 22);
        AddControl(L"EDIT", L"857", WS_BORDER | ES_NUMBER,
                   ID_H, 250, 102, 80, 25);

        AddControl(L"STATIC", L"Порог детализации:", 0,
                   0, 20, 145, 150, 22);

        AddControl(L"EDIT", L"70", WS_BORDER | ES_NUMBER,
                   ID_THRESHOLD, 180, 142, 70, 25);

        AddControl(L"BUTTON", L"СТАРТ (F6)", BS_PUSHBUTTON,
                   ID_START, 20, 190, 145, 38);

        AddControl(L"BUTTON", L"СТОП (F7)", BS_PUSHBUTTON,
                   ID_STOP, 180, 190, 145, 38);

        statusLabel = AddControl(
            L"STATIC", L"Готово.", 0, 0,
            20, 245, 450, 25
        );

        RegisterHotKey(hwnd, 1, 0, VK_F6);
        RegisterHotKey(hwnd, 2, 0, VK_F7);
        break;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_LOAD: LoadImage(); break;
        case ID_START: StartDrawing(); break;
        case ID_STOP: StopDrawing(); break;
        }
        break;

    case WM_HOTKEY:
        if (wp == 1) StartDrawing();
        if (wp == 2) StopDrawing();
        break;

    case WM_DESTROY:
        stopRequested = true;
        UnregisterHotKey(hwnd, 1);
        UnregisterHotKey(hwnd, 2);
        PostQuitMessage(0);
        break;

    default:
        return DefWindowProcW(hwnd, msg, wp, lp);
    }

    return 0;
}

int WINAPI WinMain(
    HINSTANCE instance, HINSTANCE,
    LPSTR, int show
) {
    GdiplusStartupInput gdiplusInput;
    if (GdiplusStartup(&gdiplusToken, &gdiplusInput, nullptr) != Ok)
        return 1;

    const wchar_t CLASS_NAME[] = L"OverChessAutoDrawer";

    WNDCLASSW wc{};
    wc.lpfnWndProc = WindowProc;
    wc.hInstance = instance;
    wc.lpszClassName = CLASS_NAME;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);

    RegisterClassW(&wc);

    HWND hwnd = CreateWindowExW(
        0, CLASS_NAME, L"OverChess AutoDrawer C++",
        WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
        CW_USEDEFAULT, CW_USEDEFAULT,
        500, 330, nullptr, nullptr, instance, nullptr
    );

    if (!hwnd) {
        GdiplusShutdown(gdiplusToken);
        return 1;
    }

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    GdiplusShutdown(gdiplusToken);
    return 0;
}

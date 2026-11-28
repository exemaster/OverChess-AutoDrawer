// ============================================================================
//  Overchess AutoDraw  —  быстрая авторисовалка для игры Overchess
//  Win32 + DirectX11 + Dear ImGui. Рисование через SendInput.
// ============================================================================
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <d3d11.h>
#include <commdlg.h>
#include <shellapi.h>
#include <mmsystem.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <execution>
#include <fstream>
#include <numeric>
#include <string>
#include <thread>
#include <vector>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#define STB_IMAGE_IMPLEMENTATION
#define STBI_WINDOWS_UTF8
#include "stb_image.h"

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ============================================================================
//  Данные и настройки
// ============================================================================
struct PalEntry {
    char  name[32] = "Цвет";
    float col[3]   = {0, 0, 0};
    int   sx = -1, sy = -1;   // позиция образца цвета на экране (для выбора цвета в игре)
    bool  use  = true;        // участвует в подборе цветов
    bool  skip = false;       // «фон»: не рисовать (цвет холста)
};

struct Cfg {
    // холст
    int canvasW = 1406, canvasH = 848, offX = 0, offY = 0;
    bool showOverlay = true, ovPreview = true;
    int  overlayAlpha = 120;
    // картинка
    int   fit = 0;
    float scale = 1.f;
    int   imgX = 0, imgY = 0;
    bool  flipH = false, flipV = false, invert = false;
    float brightness = 0.f, contrast = 1.f, gamma = 1.f, saturation = 1.f, sharpen = 0.f;
    // режим
    int   mode = 0;           // 0 ч/б, 1 палитра, 2 контуры
    int   dither = 1;         // 0 нет, 1 Floyd-Steinberg, 2 Atkinson, 3 Bayer
    float ditherStr = 0.85f;
    float threshold = 0.5f;
    float edgeBlur = 1.2f, edgeThr = 0.18f, edgeGain = 1.5f;
    bool  edgeThin = true;
    int   inkIdx = 0;
    // штрихи
    int step = 2, direction = 0, order = 0, gapFill = 1, minRun = 1;
    bool selectColors = true;
    // скорость
    int  maxSeg = 0, batch = 128, batchDelayUs = 300, pointDelayUs = 0, downDelayUs = 400;
    int  colorDelayMs = 250, countdown = 5;
    bool minimize = true;
};

struct Grid {
    int w = 0, h = 0;
    std::vector<float>   rgb;  // 3 на ячейку
    std::vector<float>   a;
    std::vector<uint8_t> idx;  // индекс палитры, 255 = не рисовать
};

struct Seg { int a, b, l; };
struct ColorPass { int pal; std::vector<Seg> s; };

struct Tex8 { int w = 0, h = 0; std::vector<uint8_t> px; };

static Cfg                    g_cfg;
static std::vector<PalEntry>  g_pal;
static std::vector<Tex8>      g_mips;
static Grid                   g_grid;
static std::vector<ColorPass> g_passes;
static size_t g_nStrokes = 0, g_nEvents = 0;
static bool   g_dirty = true;
static std::string g_imgName = "(изображение не загружено)";
static std::string g_lastImage;
static int    g_srcW = 0, g_srcH = 0;
static std::string g_msg;

static HWND  g_hwnd = nullptr, g_ov = nullptr;
static float g_scale = 1.f;

// --- D3D
static ID3D11Device*           g_dev = nullptr;
static ID3D11DeviceContext*    g_ctx = nullptr;
static IDXGISwapChain*         g_sc  = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static bool g_occluded = false;
static UINT g_resizeW = 0, g_resizeH = 0;
static ID3D11ShaderResourceView *g_texRes = nullptr, *g_texAdj = nullptr;
static int g_prevMode = 0;

// --- overlay
static std::vector<uint32_t> g_ovPix;
static int  g_ovW = 0, g_ovH = 0;
static bool g_ovSuppressed = false;

#define WM_APP_STATE (WM_APP + 1)

// ============================================================================
//  Утилиты
// ============================================================================
static std::string w2u(const wchar_t* w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(n > 0 ? n - 1 : 0, '\0');
    if (n > 1) WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}
static std::wstring u2w(const std::string& s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    std::wstring w(n > 0 ? n - 1 : 0, L'\0');
    if (n > 1) MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, w.data(), n);
    return w;
}
static void sleepUs(long long us) {
    if (us <= 0) return;
    static LARGE_INTEGER f = {};
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    LARGE_INTEGER a, b;
    QueryPerformanceCounter(&a);
    long long target = us * f.QuadPart / 1000000LL;
    for (;;) {
        QueryPerformanceCounter(&b);
        long long el = b.QuadPart - a.QuadPart;
        if (el >= target) break;
        long long remUs = (target - el) * 1000000LL / f.QuadPart;
        if (remUs > 1500) Sleep(1); else YieldProcessor();
    }
}
static RECT canvasRect() {
    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int l = (sw - g_cfg.canvasW) / 2 + g_cfg.offX;
    int t = (sh - g_cfg.canvasH) / 2 + g_cfg.offY;
    return RECT{l, t, l + g_cfg.canvasW, t + g_cfg.canvasH};
}
static std::wstring exeSibling(const wchar_t* name) {
    wchar_t p[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, p, (DWORD)(sizeof(p) / sizeof(p[0])));
    std::wstring s = p;
    size_t k = s.find_last_of(L"\\/");
    return (k == std::wstring::npos ? std::wstring() : s.substr(0, k + 1)) + name;
}
static inline float clamp01(float v) { return v < 0.f ? 0.f : (v > 1.f ? 1.f : v); }
static inline float lumaOf(float r, float g, float b) { return 0.2126f * r + 0.7152f * g + 0.0722f * b; }

// ============================================================================
//  Сохранение / загрузка настроек
// ============================================================================
struct Fld { const char* n; char t; void* p; };
static std::vector<Fld> cfgFields(Cfg& c) {
#define FI(x) {#x, 'i', &c.x}
#define FF(x) {#x, 'f', &c.x}
#define FB(x) {#x, 'b', &c.x}
    return {
        FI(canvasW), FI(canvasH), FI(offX), FI(offY), FB(showOverlay), FB(ovPreview), FI(overlayAlpha),
        FI(fit), FF(scale), FI(imgX), FI(imgY), FB(flipH), FB(flipV), FB(invert),
        FF(brightness), FF(contrast), FF(gamma), FF(saturation), FF(sharpen),
        FI(mode), FI(dither), FF(ditherStr), FF(threshold), FF(edgeBlur), FF(edgeThr), FF(edgeGain), FB(edgeThin), FI(inkIdx),
        FI(step), FI(direction), FI(order), FI(gapFill), FI(minRun), FB(selectColors),
        FI(maxSeg), FI(batch), FI(batchDelayUs), FI(pointDelayUs), FI(downDelayUs), FI(colorDelayMs), FI(countdown), FB(minimize)
    };
#undef FI
#undef FF
#undef FB
}
static void defaultPalette() {
    g_pal.clear();
    PalEntry a; snprintf(a.name, sizeof(a.name), "Чёрный"); a.col[0] = a.col[1] = a.col[2] = 0.f; g_pal.push_back(a);
    PalEntry b; snprintf(b.name, sizeof(b.name), "Белый");  b.col[0] = b.col[1] = b.col[2] = 1.f; b.skip = true; g_pal.push_back(b);
}
static void saveSettings() {
    std::ofstream f(exeSibling(L"overchess_autodraw.cfg"));
    if (!f) return;
    for (auto& fl : cfgFields(g_cfg)) {
        if (fl.t == 'i') f << fl.n << '=' << *(int*)fl.p << '\n';
        else if (fl.t == 'f') f << fl.n << '=' << *(float*)fl.p << '\n';
        else f << fl.n << '=' << (int)*(bool*)fl.p << '\n';
    }
    for (auto& p : g_pal)
        f << "pal=" << p.name << '|' << p.col[0] << '|' << p.col[1] << '|' << p.col[2] << '|' << p.sx << '|' << p.sy
          << '|' << (int)p.use << '|' << (int)p.skip << '\n';
    if (!g_lastImage.empty()) f << "image=" << g_lastImage << '\n';
}
static void loadSettings() {
    std::ifstream f(exeSibling(L"overchess_autodraw.cfg"));
    if (!f) return;
    auto fields = cfgFields(g_cfg);
    std::vector<PalEntry> pal;
    std::string line;
    while (std::getline(f, line)) {
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), v = line.substr(eq + 1);
        if (k == "pal") {
            PalEntry p; char nm[64] = {}; int use = 1, skip = 0;
            if (sscanf(v.c_str(), "%31[^|]|%f|%f|%f|%d|%d|%d|%d", nm, &p.col[0], &p.col[1], &p.col[2], &p.sx, &p.sy, &use, &skip) >= 4) {
                snprintf(p.name, sizeof(p.name), "%s", nm);
                p.use = use != 0; p.skip = skip != 0;
                pal.push_back(p);
            }
        } else if (k == "image") {
            g_lastImage = v;
        } else {
            for (auto& fl : fields) if (k == fl.n) {
                if (fl.t == 'i') *(int*)fl.p = atoi(v.c_str());
                else if (fl.t == 'f') *(float*)fl.p = (float)atof(v.c_str());
                else *(bool*)fl.p = atoi(v.c_str()) != 0;
            }
        }
    }
    if (!pal.empty()) g_pal = pal;
    g_cfg.step = std::clamp(g_cfg.step, 1, 32);
    g_cfg.canvasW = std::clamp(g_cfg.canvasW, 16, 8000);
    g_cfg.canvasH = std::clamp(g_cfg.canvasH, 16, 8000);
}

// ============================================================================
//  Загрузка изображения + мипмапы (качественный даунскейл)
// ============================================================================
static bool loadImage(const std::wstring& wpath) {
    char u8[2048];
    stbi_convert_wchar_to_utf8(u8, sizeof(u8), wpath.c_str());
    int w, h, n;
    stbi_uc* d = stbi_load(u8, &w, &h, &n, 4);
    if (!d) return false;
    g_mips.clear();
    g_mips.reserve(32);
    Tex8 t; t.w = w; t.h = h; t.px.assign(d, d + (size_t)w * h * 4);
    stbi_image_free(d);
    g_mips.push_back(std::move(t));
    while (g_mips.back().w > 1 || g_mips.back().h > 1) {
        const Tex8& s = g_mips.back();
        Tex8 m; m.w = std::max(1, s.w / 2); m.h = std::max(1, s.h / 2);
        m.px.resize((size_t)m.w * m.h * 4);
        for (int y = 0; y < m.h; ++y) for (int x = 0; x < m.w; ++x) {
            int x0 = std::min(2 * x, s.w - 1), x1 = std::min(2 * x + 1, s.w - 1);
            int y0 = std::min(2 * y, s.h - 1), y1 = std::min(2 * y + 1, s.h - 1);
            for (int c = 0; c < 4; ++c) {
                int sum = s.px[((size_t)y0 * s.w + x0) * 4 + c] + s.px[((size_t)y0 * s.w + x1) * 4 + c]
                        + s.px[((size_t)y1 * s.w + x0) * 4 + c] + s.px[((size_t)y1 * s.w + x1) * 4 + c];
                m.px[((size_t)y * m.w + x) * 4 + c] = (uint8_t)((sum + 2) / 4);
            }
        }
        g_mips.push_back(std::move(m));
    }
    g_srcW = w; g_srcH = h;
    std::string u = w2u(wpath.c_str());
    size_t k = u.find_last_of("\\/");
    g_imgName = k == std::string::npos ? u : u.substr(k + 1);
    g_lastImage = u;
    g_dirty = true;
    return true;
}
static inline void bilinear(const Tex8& t, float u, float v, float o[4]) {
    float x = u - 0.5f, y = v - 0.5f;
    int x0 = (int)std::floor(x), y0 = (int)std::floor(y);
    float fx = x - x0, fy = y - y0;
    int x1 = std::clamp(x0 + 1, 0, t.w - 1), y1 = std::clamp(y0 + 1, 0, t.h - 1);
    x0 = std::clamp(x0, 0, t.w - 1); y0 = std::clamp(y0, 0, t.h - 1);
    const uint8_t* p00 = &t.px[((size_t)y0 * t.w + x0) * 4];
    const uint8_t* p10 = &t.px[((size_t)y0 * t.w + x1) * 4];
    const uint8_t* p01 = &t.px[((size_t)y1 * t.w + x0) * 4];
    const uint8_t* p11 = &t.px[((size_t)y1 * t.w + x1) * 4];
    for (int c = 0; c < 4; ++c)
        o[c] = ((p00[c] * (1 - fx) + p10[c] * fx) * (1 - fy) + (p01[c] * (1 - fx) + p11[c] * fx) * fy) * (1.f / 255.f);
}

// ============================================================================
//  Конвейер обработки
// ============================================================================
static void buildField(const Cfg& c, Grid& g) {
    g.w = std::max(1, c.canvasW / c.step);
    g.h = std::max(1, c.canvasH / c.step);
    size_t N = (size_t)g.w * g.h;
    g.rgb.assign(N * 3, 1.f);
    g.a.assign(N, 0.f);
    if (g_mips.empty()) return;

    const Tex8& base = g_mips[0];
    float cw = (float)g.w * c.step, ch = (float)g.h * c.step;
    float bw = (float)base.w, bh = (float)base.h;
    float sx, sy;
    if (c.fit == 2) { sx = cw / bw; sy = ch / bh; }
    else {
        float f = c.fit == 0 ? std::min(cw / bw, ch / bh) : std::max(cw / bw, ch / bh);
        sx = sy = f;
    }
    sx *= c.scale; sy *= c.scale;
    float dw = bw * sx, dh = bh * sy;
    float left = cw * 0.5f + c.imgX - dw * 0.5f, top = ch * 0.5f + c.imgY - dh * 0.5f;

    float ratio = c.step / std::max(0.0001f, std::min(sx, sy));
    int level = std::clamp((int)std::floor(std::log2(std::max(1.f, ratio))), 0, (int)g_mips.size() - 1);
    const Tex8& mip = g_mips[level];
    float lvlScale = (float)(1 << level);
    int ns = c.step >= 2 ? 2 : 1;

    std::vector<int> rows(g.h);
    std::iota(rows.begin(), rows.end(), 0);
    std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int gy) {
        for (int gx = 0; gx < g.w; ++gx) {
            float acc[4] = {0, 0, 0, 0};
            for (int sj = 0; sj < ns; ++sj) for (int si = 0; si < ns; ++si) {
                float px = (gx + (si + 0.5f) / ns) * c.step, py = (gy + (sj + 0.5f) / ns) * c.step;
                float u = (px - left) / sx, v = (py - top) / sy;
                if (c.flipH) u = bw - u;
                if (c.flipV) v = bh - v;
                if (u < 0 || v < 0 || u >= bw || v >= bh) continue;
                float o[4];
                bilinear(mip, u / lvlScale, v / lvlScale, o);
                acc[0] += o[0] * o[3]; acc[1] += o[1] * o[3]; acc[2] += o[2] * o[3]; acc[3] += o[3];
            }
            float a = acc[3] / (ns * ns);
            float r = 1, gg = 1, b = 1;
            if (acc[3] > 0.0001f) { r = acc[0] / acc[3]; gg = acc[1] / acc[3]; b = acc[2] / acc[3]; }
            // композит на белом
            r = r * a + (1 - a); gg = gg * a + (1 - a); b = b * a + (1 - a);
            // коррекции
            r += c.brightness; gg += c.brightness; b += c.brightness;
            r = clamp01((r - 0.5f) * c.contrast + 0.5f);
            gg = clamp01((gg - 0.5f) * c.contrast + 0.5f);
            b = clamp01((b - 0.5f) * c.contrast + 0.5f);
            if (c.gamma != 1.f) {
                float ig = 1.f / c.gamma;
                r = std::pow(r, ig); gg = std::pow(gg, ig); b = std::pow(b, ig);
            }
            float L = lumaOf(r, gg, b);
            r = clamp01(L + (r - L) * c.saturation);
            gg = clamp01(L + (gg - L) * c.saturation);
            b = clamp01(L + (b - L) * c.saturation);
            if (c.invert) { r = 1 - r; gg = 1 - gg; b = 1 - b; }
            size_t i = (size_t)gy * g.w + gx;
            g.rgb[i * 3] = r; g.rgb[i * 3 + 1] = gg; g.rgb[i * 3 + 2] = b;
            g.a[i] = a;
        }
    });

    if (c.sharpen > 0.001f) {   // unsharp mask 3x3
        std::vector<float> src = g.rgb;
        std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int y) {
            for (int x = 0; x < g.w; ++x) for (int ch2 = 0; ch2 < 3; ++ch2) {
                float s = 0;
                for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
                    int xx = std::clamp(x + dx, 0, g.w - 1), yy = std::clamp(y + dy, 0, g.h - 1);
                    s += src[((size_t)yy * g.w + xx) * 3 + ch2];
                }
                float cc = src[((size_t)y * g.w + x) * 3 + ch2];
                g.rgb[((size_t)y * g.w + x) * 3 + ch2] = clamp01(cc + c.sharpen * (cc - s / 9.f));
            }
        });
    }
}

struct QCol { float c[3]; uint8_t t; };
struct Kern { int dx, dy; float w; };
static const Kern K_FS[] = {{1, 0, 7 / 16.f}, {-1, 1, 3 / 16.f}, {0, 1, 5 / 16.f}, {1, 1, 1 / 16.f}};
static const Kern K_AT[] = {{1, 0, 1 / 8.f}, {2, 0, 1 / 8.f}, {-1, 1, 1 / 8.f}, {0, 1, 1 / 8.f}, {1, 1, 1 / 8.f}, {0, 2, 1 / 8.f}};

static float bayer8(int x, int y) {
    int xx = x & 7, yy = y & 7, xc = xx ^ yy;
    int v = ((yy & 1) << 5) | ((xc & 1) << 4) | ((yy & 2) << 2) | ((xc & 2) << 1) | ((yy & 4) >> 1) | ((xc & 4) >> 2);
    return (v + 0.5f) / 64.f;
}
static inline int nearestQ(const std::vector<QCol>& q, float r, float g, float b) {
    int best = 0; float bd = 1e30f;
    for (int i = 0; i < (int)q.size(); ++i) {
        float dr = r - q[i].c[0], dg = g - q[i].c[1], db = b - q[i].c[2];
        float rm = (r + q[i].c[0]) * 0.5f;
        float d = (2.f + rm) * dr * dr + 4.f * dg * dg + (3.f - rm) * db * db;
        if (d < bd) { bd = d; best = i; }
    }
    return best;
}
static void quantize(Grid& g, const std::vector<QCol>& q, int dither, float str, float bias) {
    const int w = g.w, h = g.h;
    std::vector<float> wk(g.rgb);
    if (bias != 0.f) for (auto& v : wk) v = clamp01(v + bias);
    if (q.empty()) return;
    if (dither == 0 || dither == 3) {
        float spread = q.size() <= 2 ? 1.0f : 0.4f;
        std::vector<int> rows(h);
        std::iota(rows.begin(), rows.end(), 0);
        std::for_each(std::execution::par, rows.begin(), rows.end(), [&](int y) {
            for (int x = 0; x < w; ++x) {
                size_t i = (size_t)y * w + x;
                float n = dither == 3 ? (bayer8(x, y) - 0.5f) * str * spread : 0.f;
                int k = nearestQ(q, clamp01(wk[i * 3] + n), clamp01(wk[i * 3 + 1] + n), clamp01(wk[i * 3 + 2] + n));
                g.idx[i] = q[k].t;
            }
        });
        return;
    }
    const Kern* K = dither == 1 ? K_FS : K_AT;
    int nk = dither == 1 ? 4 : 6;
    for (int y = 0; y < h; ++y) {
        bool rev = (y & 1) != 0;
        for (int xi = 0; xi < w; ++xi) {
            int x = rev ? w - 1 - xi : xi;
            size_t i = (size_t)y * w + x;
            float r = clamp01(wk[i * 3]), gg = clamp01(wk[i * 3 + 1]), b = clamp01(wk[i * 3 + 2]);
            int k = nearestQ(q, r, gg, b);
            g.idx[i] = q[k].t;
            float e[3] = {(r - q[k].c[0]) * str, (gg - q[k].c[1]) * str, (b - q[k].c[2]) * str};
            for (int j = 0; j < nk; ++j) {
                int nx = x + (rev ? -K[j].dx : K[j].dx), ny = y + K[j].dy;
                if (nx < 0 || nx >= w || ny >= h) continue;
                size_t ni = (size_t)ny * w + nx;
                for (int ch = 0; ch < 3; ++ch) wk[ni * 3 + ch] += e[ch] * K[j].w;
            }
        }
    }
}

static void edgesMode(const Cfg& c, Grid& g, uint8_t ink) {
    const int w = g.w, h = g.h;
    std::vector<float> L((size_t)w * h), T((size_t)w * h);
    for (size_t i = 0; i < L.size(); ++i) L[i] = lumaOf(g.rgb[i * 3], g.rgb[i * 3 + 1], g.rgb[i * 3 + 2]);
    float sigma = c.edgeBlur;
    if (sigma > 0.25f) {
        int r = (int)std::ceil(sigma * 3);
        std::vector<float> k(2 * r + 1); float s = 0;
        for (int i = -r; i <= r; ++i) { k[i + r] = std::exp(-(i * i) / (2 * sigma * sigma)); s += k[i + r]; }
        for (auto& v : k) v /= s;
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            float a = 0; for (int i = -r; i <= r; ++i) a += L[(size_t)y * w + std::clamp(x + i, 0, w - 1)] * k[i + r];
            T[(size_t)y * w + x] = a;
        }
        for (int y = 0; y < h; ++y) for (int x = 0; x < w; ++x) {
            float a = 0; for (int i = -r; i <= r; ++i) a += T[(size_t)std::clamp(y + i, 0, h - 1) * w + x] * k[i + r];
            L[(size_t)y * w + x] = a;
        }
    }
    std::vector<float> mag((size_t)w * h, 0.f);
    std::vector<uint8_t> sec((size_t)w * h, 0);
    auto at = [&](int x, int y) { return L[(size_t)y * w + x]; };
    for (int y = 1; y < h - 1; ++y) for (int x = 1; x < w - 1; ++x) {
        float gx = (at(x + 1, y - 1) + 2 * at(x + 1, y) + at(x + 1, y + 1)) - (at(x - 1, y - 1) + 2 * at(x - 1, y) + at(x - 1, y + 1));
        float gy = (at(x - 1, y + 1) + 2 * at(x, y + 1) + at(x + 1, y + 1)) - (at(x - 1, y - 1) + 2 * at(x, y - 1) + at(x + 1, y - 1));
        size_t i = (size_t)y * w + x;
        mag[i] = std::sqrt(gx * gx + gy * gy) * 0.25f * c.edgeGain;
        float ang = std::atan2(gy, gx);
        sec[i] = (uint8_t)(((int)std::lround(ang / 0.78539816f) + 8) % 4);
    }
    static const int DX[4] = {1, 1, 0, -1}, DY[4] = {0, 1, 1, 1};
    for (int y = 1; y < h - 1; ++y) for (int x = 1; x < w - 1; ++x) {
        size_t i = (size_t)y * w + x;
        float m = mag[i];
        if (m <= c.edgeThr) continue;
        if (c.edgeThin) {
            int s = sec[i];
            float m1 = mag[(size_t)(y + DY[s]) * w + (x + DX[s])];
            float m2 = mag[(size_t)(y - DY[s]) * w + (x - DX[s])];
            if (m < m1 || m < m2) continue;
        }
        g.idx[i] = ink;
    }
}

static void process(const Cfg& c, Grid& g) {
    buildField(c, g);
    g.idx.assign((size_t)g.w * g.h, 255);
    if (g_mips.empty() || g_pal.empty()) return;
    int ink = std::clamp(c.inkIdx, 0, (int)g_pal.size() - 1);
    if (c.mode == 2) {
        edgesMode(c, g, (uint8_t)ink);
    } else if (c.mode == 0) {
        std::vector<QCol> q = {{{0, 0, 0}, (uint8_t)ink}, {{1, 1, 1}, 255}};
        quantize(g, q, c.dither, c.ditherStr, 0.5f - c.threshold);
    } else {
        std::vector<QCol> q;
        for (int i = 0; i < (int)g_pal.size() && i < 254; ++i)
            if (g_pal[i].use) q.push_back({{g_pal[i].col[0], g_pal[i].col[1], g_pal[i].col[2]}, (uint8_t)(g_pal[i].skip ? 255 : i)});
        quantize(g, q, c.dither, c.ditherStr, 0.f);
    }
    for (size_t i = 0; i < g.idx.size(); ++i) if (g.a[i] < 0.5f) g.idx[i] = 255;
}

// ============================================================================
//  Генерация штрихов (прогоны по строкам) — оптимизировано под скорость
// ============================================================================
static void buildStrokes(const Cfg& c, const Grid& g) {
    g_passes.clear(); g_nStrokes = 0; g_nEvents = 0;
    std::vector<int> cnt(256, 0);
    for (uint8_t v : g.idx) cnt[v]++;
    std::vector<int> ord;
    for (int i = 0; i < (int)g_pal.size() && i < 255; ++i) if (cnt[i] > 0) ord.push_back(i);
    auto lum = [&](int i) { return lumaOf(g_pal[i].col[0], g_pal[i].col[1], g_pal[i].col[2]); };
    if (c.order == 0) std::sort(ord.begin(), ord.end(), [&](int a, int b) { return cnt[a] > cnt[b]; });
    else if (c.order == 1) std::sort(ord.begin(), ord.end(), [&](int a, int b) { return lum(a) > lum(b); });
    else if (c.order == 2) std::sort(ord.begin(), ord.end(), [&](int a, int b) { return lum(a) < lum(b); });

    bool horiz = c.direction == 0;
    int lines = horiz ? g.h : g.w, along = horiz ? g.w : g.h;
    auto get = [&](int l, int a) -> uint8_t { return horiz ? g.idx[(size_t)l * g.w + a] : g.idx[(size_t)a * g.w + l]; };

    for (int pc : ord) {
        ColorPass pass; pass.pal = pc;
        std::vector<Seg> row;
        for (int l = 0; l < lines; ++l) {
            row.clear();
            int a = 0;
            while (a < along) {
                if (get(l, a) != pc) { ++a; continue; }
                int s = a;
                while (a < along && get(l, a) == pc) ++a;
                int e = a - 1;
                if (!row.empty() && s - row.back().b - 1 <= c.gapFill) row.back().b = e;
                else row.push_back({s, e, l});
            }
            row.erase(std::remove_if(row.begin(), row.end(), [&](const Seg& r) { return r.b - r.a + 1 < c.minRun; }), row.end());
            if (l & 1) {
                std::reverse(row.begin(), row.end());
                for (auto& r : row) std::swap(r.a, r.b);
            }
            for (auto& r : row) pass.s.push_back(r);
        }
        g_nStrokes += pass.s.size();
        for (auto& s : pass.s) {
            g_nEvents += 3;
            if (s.a != s.b) {
                g_nEvents += 1;
                if (c.maxSeg > 0) g_nEvents += (size_t)(std::abs(s.b - s.a) * c.step / c.maxSeg);
            }
        }
        if (!pass.s.empty()) g_passes.push_back(std::move(pass));
    }
}

// ============================================================================
//  D3D / текстуры предпросмотра
// ============================================================================
static ID3D11ShaderResourceView* makeSRV(int w, int h, const uint32_t* data) {
    if (!g_dev || w <= 0 || h <= 0) return nullptr;
    D3D11_TEXTURE2D_DESC d = {};
    d.Width = w; d.Height = h; d.MipLevels = 1; d.ArraySize = 1;
    d.Format = DXGI_FORMAT_R8G8B8A8_UNORM; d.SampleDesc.Count = 1;
    d.Usage = D3D11_USAGE_IMMUTABLE; d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA sd = {data, (UINT)(w * 4), 0};
    ID3D11Texture2D* t = nullptr;
    if (FAILED(g_dev->CreateTexture2D(&d, &sd, &t))) return nullptr;
    ID3D11ShaderResourceView* srv = nullptr;
    g_dev->CreateShaderResourceView(t, nullptr, &srv);
    t->Release();
    return srv;
}

static void ovApply() {
    if (!g_ov) return;
    RECT r = canvasRect();
    bool vis = g_cfg.showOverlay && !g_ovSuppressed;
    SetLayeredWindowAttributes(g_ov, RGB(255, 0, 255), (BYTE)std::clamp(g_cfg.overlayAlpha, 10, 255), LWA_COLORKEY | LWA_ALPHA);
    SetWindowPos(g_ov, HWND_TOPMOST, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOACTIVATE | (vis ? SWP_SHOWWINDOW : SWP_HIDEWINDOW));
    InvalidateRect(g_ov, nullptr, TRUE);
}
static void ovSuppress(bool s) { g_ovSuppressed = s; ovApply(); }

static void makePreviews(const Grid& g) {
    size_t N = (size_t)g.w * g.h;
    std::vector<uint32_t> A(N), B(N);
    g_ovPix.assign(N, 0x00FF00FF);
    for (size_t i = 0; i < N; ++i) {
        auto cv = [](float v) { return (uint32_t)(clamp01(v) * 255.f + 0.5f); };
        uint32_t r = cv(g.rgb[i * 3]), gg = cv(g.rgb[i * 3 + 1]), b = cv(g.rgb[i * 3 + 2]);
        A[i] = (g.a[i] >= 0.5f ? 0xFF000000u : 0u) | (b << 16) | (gg << 8) | r;
        uint8_t id = g.idx[i];
        if (id != 255 && id < g_pal.size()) {
            uint32_t pr = cv(g_pal[id].col[0]), pg = cv(g_pal[id].col[1]), pb = cv(g_pal[id].col[2]);
            B[i] = 0xFF000000u | (pb << 16) | (pg << 8) | pr;
            g_ovPix[i] = (pr << 16) | (pg << 8) | pb;
            if (g_ovPix[i] == 0x00FF00FF) g_ovPix[i] = 0x00FE00FF;
        } else B[i] = 0;
    }
    if (g_texRes) { g_texRes->Release(); g_texRes = nullptr; }
    if (g_texAdj) { g_texAdj->Release(); g_texAdj = nullptr; }
    g_texRes = makeSRV(g.w, g.h, B.data());
    g_texAdj = makeSRV(g.w, g.h, A.data());
    g_ovW = g.w; g_ovH = g.h;
    ovApply();
}

static void rebuildAll() {
    process(g_cfg, g_grid);
    buildStrokes(g_cfg, g_grid);
    makePreviews(g_grid);
    g_dirty = false;
}

// ============================================================================
//  Исполнитель рисования (отдельный поток, SendInput)
// ============================================================================
struct Runner {
    std::atomic<bool>  running{false}, abort{false}, paused{false};
    std::atomic<float> progress{0.f};
    std::atomic<int>   state{0};      // 0 ожидание, 1 отсчёт, 2 рисую, 3 готово, 4 прервано
    std::atomic<int>   cd{0};
    std::thread        th;
} g_run;

struct Job {
    Cfg cfg; std::vector<PalEntry> pal; std::vector<ColorPass> passes;
    int ox, oy, step; bool horiz; size_t total;
};

struct Sender {
    const Cfg& c; int sw, sh; std::vector<INPUT> buf; int lx = 0, ly = 0; bool down = false;
    explicit Sender(const Cfg& cc) : c(cc) {
        sw = GetSystemMetrics(SM_CXSCREEN); sh = GetSystemMetrics(SM_CYSCREEN);
        buf.reserve(c.batch + 8);
    }
    INPUT mk(int x, int y, DWORD extra) {
        INPUT in = {};
        in.type = INPUT_MOUSE;
        x = std::clamp(x, 0, sw - 1); y = std::clamp(y, 0, sh - 1);
        in.mi.dx = (LONG)(((long long)x * 65535 + (sw - 1) / 2) / (sw - 1));
        in.mi.dy = (LONG)(((long long)y * 65535 + (sh - 1) / 2) / (sh - 1));
        in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | extra;
        return in;
    }
    void flush() { if (!buf.empty()) { SendInput((UINT)buf.size(), buf.data(), sizeof(INPUT)); buf.clear(); } }
    void push(const INPUT& in) {
        buf.push_back(in);
        if (c.pointDelayUs > 0) { flush(); sleepUs(c.pointDelayUs); }
        else if ((int)buf.size() >= c.batch) { flush(); if (c.batchDelayUs > 0) sleepUs(c.batchDelayUs); }
    }
    void move(int x, int y) { lx = x; ly = y; push(mk(x, y, 0)); }
    void press() { down = true; push(mk(lx, ly, MOUSEEVENTF_LEFTDOWN)); if (c.downDelayUs > 0) { flush(); sleepUs(c.downDelayUs); } }
    void release() { push(mk(lx, ly, MOUSEEVENTF_LEFTUP)); down = false; }
    void click(int x, int y) {
        move(x, y); flush(); sleepUs(40000);
        press(); flush(); sleepUs(40000);
        release(); flush();
    }
    void stroke(int x0, int y0, int x1, int y1) {
        move(x0, y0); press();
        if (x0 != x1 || y0 != y1) {
            if (c.maxSeg > 0) {
                double dx = x1 - x0, dy = y1 - y0, d = std::sqrt(dx * dx + dy * dy);
                int n = (int)std::ceil(d / c.maxSeg);
                for (int i = 1; i < n; ++i) move(x0 + (int)std::lround(dx * i / n), y0 + (int)std::lround(dy * i / n));
            }
            move(x1, y1);
        }
        release();
    }
    void releaseButton() { if (down) { release(); } flush(); }
};

static void workerMain(Job job) {
    timeBeginPeriod(1);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    g_run.state = 1;
    PostMessageW(g_hwnd, WM_APP_STATE, 1, 0);
    for (int s = job.cfg.countdown; s > 0 && !g_run.abort; --s) {
        g_run.cd = s;
        for (int i = 0; i < 20 && !g_run.abort; ++i) Sleep(50);
    }
    if (!g_run.abort) {
        g_run.state = 2;
        Sender snd(job.cfg);
        size_t done = 0;
        for (auto& p : job.passes) {
            if (g_run.abort) break;
            const PalEntry& pe = job.pal[p.pal];
            if (job.cfg.selectColors && pe.sx >= 0) { snd.click(pe.sx, pe.sy); sleepUs((long long)job.cfg.colorDelayMs * 1000); }
            for (auto& s : p.s) {
                if (g_run.abort) break;
                while (g_run.paused && !g_run.abort) Sleep(30);
                if ((GetAsyncKeyState(VK_ESCAPE) & 0x8000) || (GetAsyncKeyState(VK_F9) & 0x8000)) { g_run.abort = true; break; }
                int x0, y0, x1, y1;
                if (job.horiz) {
                    x0 = job.ox + (int)((s.a + 0.5) * job.step); x1 = job.ox + (int)((s.b + 0.5) * job.step);
                    y0 = y1 = job.oy + (int)((s.l + 0.5) * job.step);
                } else {
                    y0 = job.oy + (int)((s.a + 0.5) * job.step); y1 = job.oy + (int)((s.b + 0.5) * job.step);
                    x0 = x1 = job.ox + (int)((s.l + 0.5) * job.step);
                }
                snd.stroke(x0, y0, x1, y1);
                ++done;
                if ((done & 31) == 0) g_run.progress = (float)done / (float)std::max<size_t>(1, job.total);
            }
        }
        snd.releaseButton();
        g_run.progress = g_run.abort ? g_run.progress.load() : 1.f;
    }
    g_run.state = g_run.abort ? 4 : 3;
    timeEndPeriod(1);
    PostMessageW(g_hwnd, WM_APP_STATE, 0, 0);
    g_run.running = false;
}

static void startDraw() {
    if (g_run.running) return;
    if (g_dirty) rebuildAll();
    if (g_passes.empty()) { g_msg = "Нечего рисовать: загрузите изображение."; return; }
    if (g_run.th.joinable()) g_run.th.join();
    Job j;
    j.cfg = g_cfg; j.pal = g_pal; j.passes = g_passes; j.step = g_cfg.step; j.horiz = g_cfg.direction == 0;
    RECT r = canvasRect();
    j.ox = r.left + (g_cfg.canvasW - g_grid.w * g_cfg.step) / 2;
    j.oy = r.top + (g_cfg.canvasH - g_grid.h * g_cfg.step) / 2;
    j.total = g_nStrokes;
    g_run.abort = false; g_run.paused = false; g_run.progress = 0.f; g_run.running = true;
    g_run.th = std::thread(workerMain, std::move(j));
}

// ============================================================================
//  Захват цвета/позиции образца палитры
// ============================================================================
static struct Cap { bool active = false; int idx = -1; ULONGLONG t0 = 0; } g_cap;

static void startCapture(int i) {
    g_cap.active = true; g_cap.idx = i; g_cap.t0 = GetTickCount64();
    ovSuppress(true);
    ShowWindow(g_hwnd, SW_MINIMIZE);
}
static void pollCapture() {
    if (!g_cap.active) return;
    bool f7 = (GetAsyncKeyState(VK_F7) & 0x8000) != 0;
    bool esc = (GetAsyncKeyState(VK_ESCAPE) & 0x8000) != 0;
    bool timeout = GetTickCount64() - g_cap.t0 > 30000;
    if (!f7 && !esc && !timeout) return;
    if (f7 && g_cap.idx >= 0 && g_cap.idx < (int)g_pal.size()) {
        POINT pt; GetCursorPos(&pt);
        HDC dc = GetDC(nullptr);
        long sr = 0, sg = 0, sb = 0; int n = 0;
        for (int dy = -1; dy <= 1; ++dy) for (int dx = -1; dx <= 1; ++dx) {
            COLORREF cr = GetPixel(dc, pt.x + dx, pt.y + dy);
            if (cr == CLR_INVALID) continue;
            sr += GetRValue(cr); sg += GetGValue(cr); sb += GetBValue(cr); ++n;
        }
        ReleaseDC(nullptr, dc);
        PalEntry& p = g_pal[g_cap.idx];
        p.sx = pt.x; p.sy = pt.y;
        if (n > 0) { p.col[0] = sr / (255.f * n); p.col[1] = sg / (255.f * n); p.col[2] = sb / (255.f * n); }
        g_dirty = true;
    }
    g_cap.active = false;
    ShowWindow(g_hwnd, SW_RESTORE);
    ovSuppress(false);
}

static void pollHotkeys() {
    static bool p8 = false, p9 = false, p10 = false;
    bool k8 = (GetAsyncKeyState(VK_F8) & 0x8000) != 0;
    bool k9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
    bool k10 = (GetAsyncKeyState(VK_F10) & 0x8000) != 0;
    if (k8 && !p8 && !g_cap.active) startDraw();
    if (k9 && !p9) g_run.abort = true;
    if (k10 && !p10 && g_run.running) g_run.paused = !g_run.paused;
    p8 = k8; p9 = k9; p10 = k10;
}

// ============================================================================
//  Оверлей-рамка поверх игры
// ============================================================================
static LRESULT CALLBACK OvProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_ERASEBKGND) return 1;
    if (m == WM_PAINT) {
        PAINTSTRUCT ps; HDC dc = BeginPaint(h, &ps);
        RECT rc; GetClientRect(h, &rc);
        HBRUSH kb = CreateSolidBrush(RGB(255, 0, 255));
        FillRect(dc, &rc, kb); DeleteObject(kb);
        if (g_cfg.ovPreview && !g_ovPix.empty()) {
            BITMAPINFO bi = {};
            bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
            bi.bmiHeader.biWidth = g_ovW; bi.bmiHeader.biHeight = -g_ovH;
            bi.bmiHeader.biPlanes = 1; bi.bmiHeader.biBitCount = 32; bi.bmiHeader.biCompression = BI_RGB;
            SetStretchBltMode(dc, COLORONCOLOR);
            int dw = g_ovW * g_cfg.step, dh = g_ovH * g_cfg.step;
            int ox = (rc.right - dw) / 2, oy = (rc.bottom - dh) / 2;
            StretchDIBits(dc, ox, oy, dw, dh, 0, 0, g_ovW, g_ovH, g_ovPix.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
        }
        HPEN pen = CreatePen(PS_SOLID, 2, RGB(90, 200, 255));
        HGDIOBJ op = SelectObject(dc, pen), ob = SelectObject(dc, GetStockObject(NULL_BRUSH));
        Rectangle(dc, 1, 1, rc.right - 1, rc.bottom - 1);
        int cx = rc.right / 2, cy = rc.bottom / 2;
        MoveToEx(dc, cx - 12, cy, nullptr); LineTo(dc, cx + 13, cy);
        MoveToEx(dc, cx, cy - 12, nullptr); LineTo(dc, cx, cy + 13);
        SelectObject(dc, op); SelectObject(dc, ob); DeleteObject(pen);
        EndPaint(h, &ps);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

// ============================================================================
//  UI
// ============================================================================
static void setupStyle(float s) {
    ImGuiStyle& st = ImGui::GetStyle();
    st = ImGuiStyle();
    ImGui::StyleColorsDark();
    st.WindowRounding = 0; st.ChildRounding = 10; st.FrameRounding = 7; st.GrabRounding = 7;
    st.PopupRounding = 8; st.TabRounding = 7; st.ScrollbarRounding = 9; st.ScrollbarSize = 12;
    st.FramePadding = ImVec2(10, 6); st.ItemSpacing = ImVec2(10, 8); st.WindowPadding = ImVec2(14, 12);
    st.FrameBorderSize = 0; st.ChildBorderSize = 1;
    ImVec4* c = st.Colors;
    ImVec4 acc(0.38f, 0.55f, 1.0f, 1), accH(0.48f, 0.64f, 1.0f, 1), accA(0.30f, 0.45f, 0.9f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.067f, 0.074f, 0.098f, 1);
    c[ImGuiCol_ChildBg] = ImVec4(0.094f, 0.104f, 0.14f, 1);
    c[ImGuiCol_PopupBg] = ImVec4(0.11f, 0.12f, 0.16f, 0.98f);
    c[ImGuiCol_Border] = ImVec4(0.2f, 0.22f, 0.3f, 0.6f);
    c[ImGuiCol_FrameBg] = ImVec4(0.14f, 0.155f, 0.21f, 1);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.18f, 0.2f, 0.27f, 1);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.22f, 0.25f, 0.33f, 1);
    c[ImGuiCol_Button] = ImVec4(0.2f, 0.25f, 0.4f, 1);
    c[ImGuiCol_ButtonHovered] = acc; c[ImGuiCol_ButtonActive] = accA;
    c[ImGuiCol_Header] = ImVec4(0.2f, 0.25f, 0.4f, 1); c[ImGuiCol_HeaderHovered] = accH; c[ImGuiCol_HeaderActive] = accA;
    c[ImGuiCol_SliderGrab] = acc; c[ImGuiCol_SliderGrabActive] = accH; c[ImGuiCol_CheckMark] = accH;
    c[ImGuiCol_Tab] = ImVec4(0.12f, 0.13f, 0.18f, 1); c[ImGuiCol_TabHovered] = acc;
    c[ImGuiCol_TabSelected] = ImVec4(0.24f, 0.34f, 0.62f, 1);
    c[ImGuiCol_PlotHistogram] = acc;
    c[ImGuiCol_Separator] = ImVec4(0.2f, 0.22f, 0.3f, 1);
    st.ScaleAllSizes(s);
}

static void chg(bool v) { if (v) g_dirty = true; }
static void tip(const char* t) {
    if (ImGui::IsItemHovered()) { ImGui::BeginTooltip(); ImGui::PushTextWrapPos(ImGui::GetFontSize() * 24); ImGui::TextUnformatted(t); ImGui::PopTextWrapPos(); ImGui::EndTooltip(); }
}
static void openImageDialog() {
    wchar_t buf[MAX_PATH * 4] = {0};
    OPENFILENAMEW o = {};
    o.lStructSize = sizeof(o); o.hwndOwner = g_hwnd;
    o.lpstrFilter = L"Изображения\0*.png;*.jpg;*.jpeg;*.bmp;*.tga;*.gif;*.psd;*.pic;*.ppm;*.pgm\0Все файлы\0*.*\0";
    o.lpstrFile = buf; o.nMaxFile = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER | OFN_NOCHANGEDIR;
    if (GetOpenFileNameW(&o)) {
        if (!loadImage(buf)) g_msg = "Не удалось загрузить файл (поддерживаются PNG/JPG/BMP/TGA/GIF/PSD/PPM)";
        else g_msg.clear();
    }
}

static void tabImage() {
    float S = g_scale;
    if (ImGui::Button("Открыть изображение…", ImVec2(-1, 38 * S))) openImageDialog();
    ImGui::TextWrapped("%s", g_imgName.c_str());
    if (g_srcW) ImGui::TextDisabled("Размер: %d × %d px. Можно перетащить файл в окно.", g_srcW, g_srcH);
    else ImGui::TextDisabled("Перетащите файл в окно или нажмите кнопку.");
    ImGui::SeparatorText("Положение");
    ImGui::SetNextItemWidth(-1); chg(ImGui::Combo("##fit", &g_cfg.fit, "Вписать в холст\0Заполнить холст (обрезать)\0Растянуть\0"));
    chg(ImGui::SliderFloat("Масштаб", &g_cfg.scale, 0.1f, 4.f, "%.2f×", ImGuiSliderFlags_Logarithmic));
    chg(ImGui::SliderInt("Сдвиг X", &g_cfg.imgX, -1500, 1500));
    chg(ImGui::SliderInt("Сдвиг Y", &g_cfg.imgY, -1000, 1000));
    chg(ImGui::Checkbox("Отразить ↔", &g_cfg.flipH)); ImGui::SameLine();
    chg(ImGui::Checkbox("Отразить ↕", &g_cfg.flipV)); ImGui::SameLine();
    if (ImGui::Button("Сброс")) { g_cfg.scale = 1; g_cfg.imgX = g_cfg.imgY = 0; g_cfg.flipH = g_cfg.flipV = false; g_dirty = true; }
    ImGui::SeparatorText("Цвет и резкость");
    chg(ImGui::SliderFloat("Яркость", &g_cfg.brightness, -0.5f, 0.5f, "%.2f"));
    chg(ImGui::SliderFloat("Контраст", &g_cfg.contrast, 0.3f, 3.f, "%.2f"));
    chg(ImGui::SliderFloat("Гамма", &g_cfg.gamma, 0.3f, 3.f, "%.2f"));
    chg(ImGui::SliderFloat("Насыщенность", &g_cfg.saturation, 0.f, 2.f, "%.2f"));
    chg(ImGui::SliderFloat("Резкость", &g_cfg.sharpen, 0.f, 3.f, "%.2f"));
    chg(ImGui::Checkbox("Инвертировать", &g_cfg.invert)); ImGui::SameLine();
    if (ImGui::Button("Сбросить цвет")) { g_cfg.brightness = 0; g_cfg.contrast = 1; g_cfg.gamma = 1; g_cfg.saturation = 1; g_cfg.sharpen = 0; g_cfg.invert = false; g_dirty = true; }
}

static void paletteEditor() {
    float S = g_scale;
    int remove = -1;
    for (int i = 0; i < (int)g_pal.size(); ++i) {
        ImGui::PushID(i);
        PalEntry& p = g_pal[i];
        chg(ImGui::ColorEdit3("##c", p.col, ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_NoLabel));
        ImGui::SameLine(); ImGui::SetNextItemWidth(120 * S); ImGui::InputText("##n", p.name, sizeof(p.name));
        ImGui::SameLine(); chg(ImGui::Checkbox("исп.", &p.use)); tip("Использовать цвет при подборе");
        ImGui::SameLine(); chg(ImGui::Checkbox("фон", &p.skip)); tip("«Фон»: цвет холста — не рисуется (экономит время)");
        ImGui::SameLine(); if (ImGui::SmallButton("×")) remove = i;
        if (p.sx >= 0) ImGui::TextDisabled("    образец в игре: (%d, %d)", p.sx, p.sy); else ImGui::TextDisabled("    позиция образца не задана");
        ImGui::SameLine();
        if (ImGui::SmallButton("Захват")) startCapture(i);
        tip("Окно свернётся. Наведите курсор на нужный цвет в палитре игры и нажмите F7 (Esc — отмена). Цвет и позиция запомнятся.");
        ImGui::PopID();
    }
    if (remove >= 0 && g_pal.size() > 1) { g_pal.erase(g_pal.begin() + remove); g_cfg.inkIdx = std::clamp(g_cfg.inkIdx, 0, (int)g_pal.size() - 1); g_dirty = true; }
    if (ImGui::Button("+ Добавить цвет")) { PalEntry p; snprintf(p.name, sizeof(p.name), "Цвет %d", (int)g_pal.size() + 1); g_pal.push_back(p); g_dirty = true; }
    ImGui::SameLine();
    if (ImGui::Button("Ч/Б")) { defaultPalette(); g_cfg.inkIdx = 0; g_dirty = true; }
    ImGui::SameLine();
    if (ImGui::Button("Базовые 8")) {
        static const struct { const char* n; float r, g, b; } P[] = {
            {"Чёрный", 0, 0, 0}, {"Белый", 1, 1, 1}, {"Красный", 0.9f, 0.1f, 0.1f}, {"Зелёный", 0.1f, 0.7f, 0.2f},
            {"Синий", 0.1f, 0.2f, 0.9f}, {"Жёлтый", 1, 0.9f, 0.1f}, {"Оранжевый", 1, 0.55f, 0.1f}, {"Фиолетовый", 0.6f, 0.2f, 0.8f}};
        g_pal.clear();
        for (auto& e : P) { PalEntry p; snprintf(p.name, sizeof(p.name), "%s", e.n); p.col[0] = e.r; p.col[1] = e.g; p.col[2] = e.b; p.skip = (e.r == 1 && e.g == 1 && e.b == 1); g_pal.push_back(p); }
        g_dirty = true;
    }
    ImGui::TextDisabled("Совет: для точных цветов используйте «Захват» на палитре игры.");
}

static void tabMode() {
    float S = g_scale;
    ImGui::SetNextItemWidth(-1);
    chg(ImGui::Combo("##mode", &g_cfg.mode, "Чёрно-белый (один цвет, с растром)\0Палитра игры (цветной)\0Контуры (линейный рисунок)\0"));
    if (g_cfg.mode == 0 || g_cfg.mode == 2) {
        std::string items;
        for (auto& p : g_pal) { items += p.name; items.push_back('\0'); }
        items.push_back('\0');
        g_cfg.inkIdx = std::clamp(g_cfg.inkIdx, 0, (int)g_pal.size() - 1);
        chg(ImGui::Combo("Цвет линий", &g_cfg.inkIdx, items.c_str()));
    }
    if (g_cfg.mode == 0) chg(ImGui::SliderFloat("Порог", &g_cfg.threshold, 0.05f, 0.95f, "%.2f"));
    if (g_cfg.mode == 2) {
        chg(ImGui::SliderFloat("Сглаживание", &g_cfg.edgeBlur, 0.f, 6.f, "%.1f"));
        chg(ImGui::SliderFloat("Порог контура", &g_cfg.edgeThr, 0.02f, 0.8f, "%.2f"));
        chg(ImGui::SliderFloat("Усиление", &g_cfg.edgeGain, 0.3f, 6.f, "%.2f"));
        chg(ImGui::Checkbox("Тонкие линии (подавление немаксимумов)", &g_cfg.edgeThin));
    } else {
        ImGui::SeparatorText("Растр / сглаживание цвета");
        ImGui::SetNextItemWidth(-1);
        chg(ImGui::Combo("##dith", &g_cfg.dither, "Без растра\0Floyd–Steinberg (лучшее качество)\0Atkinson (контрастный)\0Bayer 8×8 (упорядоченный)\0"));
        chg(ImGui::SliderFloat("Сила растра", &g_cfg.ditherStr, 0.f, 1.f, "%.2f"));
    }
    if (g_cfg.mode == 1) { ImGui::SeparatorText("Палитра"); paletteEditor(); }
}

static void tabDraw() {
    chg(ImGui::SliderInt("Шаг сетки = размер кисти, px", &g_cfg.step, 1, 16));
    tip("Поставьте в игре кисть такого же размера. Меньше шаг — выше детализация, но дольше рисование.");
    ImGui::TextDisabled("Сетка: %d × %d ячеек", g_grid.w, g_grid.h);
    ImGui::SetNextItemWidth(-1); chg(ImGui::Combo("##dir", &g_cfg.direction, "Горизонтальные штрихи\0Вертикальные штрихи\0"));
    ImGui::SetNextItemWidth(-1); chg(ImGui::Combo("##ord", &g_cfg.order, "Порядок цветов: больше площадь → раньше\0Порядок цветов: светлые → тёмные\0Порядок цветов: тёмные → светлые\0Порядок цветов: как в списке\0"));
    chg(ImGui::SliderInt("Склейка разрывов, ячеек", &g_cfg.gapFill, 0, 12));
    tip("Соединять штрихи, если между ними не больше N ячеек. Сильно ускоряет, чуть снижает точность.");
    chg(ImGui::SliderInt("Мин. длина штриха, ячеек", &g_cfg.minRun, 1, 12));
    tip("Отбрасывает мелкий шум (короткие штрихи). Ускоряет и «чистит» картинку.");
    ImGui::Checkbox("Автовыбор цвета в игре (клик по образцу)", &g_cfg.selectColors);
    tip("Перед каждым цветом кликнуть по сохранённой позиции образца (см. «Захват» во вкладке «Режим»).");
}

static void tabSpeed() {
    float S = g_scale;
    ImGui::TextDisabled("Быстрые пресеты:");
    if (ImGui::Button("Максимум", ImVec2(110 * S, 0))) { g_cfg.batch = 1024; g_cfg.batchDelayUs = 0; g_cfg.pointDelayUs = 0; g_cfg.downDelayUs = 0; g_cfg.maxSeg = 0; }
    ImGui::SameLine();
    if (ImGui::Button("Баланс", ImVec2(110 * S, 0))) { g_cfg.batch = 128; g_cfg.batchDelayUs = 300; g_cfg.pointDelayUs = 0; g_cfg.downDelayUs = 400; g_cfg.maxSeg = 0; }
    ImGui::SameLine();
    if (ImGui::Button("Надёжно", ImVec2(110 * S, 0))) { g_cfg.batch = 1; g_cfg.batchDelayUs = 0; g_cfg.pointDelayUs = 800; g_cfg.downDelayUs = 2500; g_cfg.maxSeg = 12; }
    ImGui::SeparatorText("Тонкая настройка");
    ImGui::SliderInt("Размер пакета событий", &g_cfg.batch, 1, 2048, "%d", ImGuiSliderFlags_Logarithmic);
    tip("Сколько событий мыши отправляется за один вызов SendInput.");
    ImGui::SliderInt("Пауза между пакетами, мкс", &g_cfg.batchDelayUs, 0, 5000);
    ImGui::SliderInt("Пауза после каждого события, мкс", &g_cfg.pointDelayUs, 0, 10000);
    tip("Если >0 — каждое событие отправляется отдельно с паузой. Самый надёжный, но медленный режим.");
    ImGui::SliderInt("Удержание после нажатия, мкс", &g_cfg.downDelayUs, 0, 20000);
    tip("Если игра «теряет» штрихи — увеличьте.");
    ImGui::SliderInt("Макс. шаг движения, px (0 = выкл)", &g_cfg.maxSeg, 0, 200);
    tip("Добавляет промежуточные точки в длинных штрихах — игры, которые рисуют по точкам, не будут «срезать» линию.");
    ImGui::SliderInt("Пауза после выбора цвета, мс", &g_cfg.colorDelayMs, 0, 2000);
    ImGui::SliderInt("Обратный отсчёт, с", &g_cfg.countdown, 0, 30);
    ImGui::Checkbox("Сворачивать окно на время рисования", &g_cfg.minimize);
}

static void tabCanvas() {
    float S = g_scale;
    bool ch = false;
    ch |= ImGui::InputInt("Ширина холста", &g_cfg.canvasW, 2, 50);
    ch |= ImGui::InputInt("Высота холста", &g_cfg.canvasH, 2, 50);
    g_cfg.canvasW = std::clamp(g_cfg.canvasW, 16, 8000); g_cfg.canvasH = std::clamp(g_cfg.canvasH, 16, 8000);
    ch |= ImGui::SliderInt("Смещение X от центра", &g_cfg.offX, -300, 300);
    ch |= ImGui::SliderInt("Смещение Y от центра", &g_cfg.offY, -300, 300);
    if (ImGui::Button("Холст 1406×848 по центру")) { g_cfg.canvasW = 1406; g_cfg.canvasH = 848; g_cfg.offX = g_cfg.offY = 0; ch = true; }
    if (ch) { g_dirty = true; ovApply(); }
    RECT r = canvasRect();
    ImGui::TextDisabled("Экран: %d × %d. Холст на экране: (%d, %d) – (%d, %d)",
                        GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN), (int)r.left, (int)r.top, (int)r.right, (int)r.bottom);
    ImGui::SeparatorText("Рамка поверх игры");
    if (ImGui::Checkbox("Показывать рамку холста", &g_cfg.showOverlay)) ovApply();
    if (ImGui::Checkbox("Показывать призрак рисунка", &g_cfg.ovPreview)) ovApply();
    if (ImGui::SliderInt("Прозрачность", &g_cfg.overlayAlpha, 10, 255)) ovApply();
    ImGui::TextDisabled("Рамка не перехватывает клики. Работает над игрой в оконном/безрамочном режиме.");
}

static void tabHelp() {
    ImGui::TextWrapped(
        "Горячие клавиши (работают из любого окна):\n"
        "  F8 — старт\n  F9 или Esc — стоп\n  F10 — пауза / продолжить\n  F7 — подтвердить захват цвета\n\n"
        "Как пользоваться:\n"
        "1. Откройте игру, холст 1406×848 по центру экрана. Включите рамку — она должна точно совпасть с холстом (при необходимости смещение во вкладке «Холст»).\n"
        "2. Загрузите картинку, подберите режим и качество (шаг сетки = размер кисти в игре).\n"
        "3. Для цветных рисунков во вкладке «Режим» → «Палитра игры» нажмите «Захват» у каждого цвета и укажите его образец в палитре игры.\n"
        "4. Нажмите «Старт» (или F8), в течение обратного отсчёта кликните по окну игры.\n\n"
        "Если игра пропускает штрихи — вкладка «Скорость»: пресет «Надёжно» или увеличьте удержание.\n"
        "Настройки сохраняются в файл overchess_autodraw.cfg рядом с программой.");
}

static void drawPreviewPanel() {
    float S = g_scale;
    ImGui::RadioButton("Результат", &g_prevMode, 0); ImGui::SameLine();
    ImGui::RadioButton("Исходник после коррекции", &g_prevMode, 1);
    ImGui::SameLine(); ImGui::TextDisabled("  штрихов: %zu   цветов: %zu", g_nStrokes, g_passes.size());
    ImVec2 av = ImGui::GetContentRegionAvail();
    float aspect = (float)g_cfg.canvasW / (float)g_cfg.canvasH;
    ImVec2 sz = av;
    if (av.x / std::max(1.f, av.y) > aspect) sz.x = av.y * aspect; else sz.y = av.x / aspect;
    sz.x = std::max(10.f, sz.x - 4); sz.y = std::max(10.f, sz.y - 4);
    ImVec2 cur = ImGui::GetCursorPos();
    ImGui::SetCursorPos(ImVec2(cur.x + (av.x - sz.x) * 0.5f, cur.y + (av.y - sz.y) * 0.5f));
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, ImVec2(p.x + sz.x, p.y + sz.y), IM_COL32(252, 252, 252, 255), 6 * S);
    ID3D11ShaderResourceView* t = g_prevMode == 0 ? g_texRes : g_texAdj;
    if (t) ImGui::Image((ImTextureID)(intptr_t)t, sz); else ImGui::Dummy(sz);
    dl->AddRect(p, ImVec2(p.x + sz.x, p.y + sz.y), IM_COL32(90, 140, 255, 255), 6 * S, 0, 2.f);
}

static void drawUI() {
    float S = g_scale;
    if (g_dirty && !ImGui::IsMouseDown(0) && !g_cap.active) rebuildAll();

    ImGuiViewport* vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->WorkPos);
    ImGui::SetNextWindowSize(vp->WorkSize);
    ImGui::Begin("root", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);

    // шапка
    ImGui::SetWindowFontScale(1.45f);
    ImGui::TextColored(ImVec4(0.45f, 0.62f, 1.f, 1), "OVERCHESS AUTODRAW");
    ImGui::SetWindowFontScale(1.f);
    ImGui::SameLine(); ImGui::TextDisabled("  быстрая авторисовалка");
    float bw = 190 * S;
    ImGui::SameLine(ImGui::GetWindowWidth() - bw * 2 - 40 * S);
    if (ImGui::Button("Открыть картинку", ImVec2(bw, 0))) openImageDialog();
    ImGui::SameLine();
    if (ImGui::Button("Сохранить настройки", ImVec2(bw, 0))) saveSettings();
    ImGui::Spacing();

    float bottomH = 92 * S;
    float mainH = ImGui::GetContentRegionAvail().y - bottomH;
    float leftW = 470 * S;
    ImGui::BeginChild("left", ImVec2(leftW, mainH), ImGuiChildFlags_Borders);
    if (ImGui::BeginTabBar("tabs")) {
        if (ImGui::BeginTabItem("Картинка")) { tabImage(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Режим")) { tabMode(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Штрихи")) { tabDraw(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Скорость")) { tabSpeed(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Холст")) { tabCanvas(); ImGui::EndTabItem(); }
        if (ImGui::BeginTabItem("Справка")) { tabHelp(); ImGui::EndTabItem(); }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    ImGui::SameLine();
    ImGui::BeginChild("right", ImVec2(0, mainH), ImGuiChildFlags_Borders);
    drawPreviewPanel();
    ImGui::EndChild();

    // нижняя панель
    ImGui::BeginChild("bottom", ImVec2(0, bottomH - 6 * S), ImGuiChildFlags_Borders);
    bool running = g_run.running.load();
    float btnH = 44 * S;
    if (!running) {
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.16f, 0.62f, 0.38f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.2f, 0.74f, 0.45f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.14f, 0.52f, 0.32f, 1));
        if (ImGui::Button("▶  СТАРТ  (F8)", ImVec2(210 * S, btnH))) startDraw();
        ImGui::PopStyleColor(3);
    } else {
        if (ImGui::Button(g_run.paused ? "▶  Продолжить (F10)" : "⏸  Пауза (F10)", ImVec2(210 * S, btnH))) g_run.paused = !g_run.paused;
        ImGui::SameLine();
        ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.75f, 0.2f, 0.22f, 1));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.88f, 0.27f, 0.3f, 1));
        if (ImGui::Button("■  СТОП  (F9)", ImVec2(170 * S, btnH))) g_run.abort = true;
        ImGui::PopStyleColor(2);
    }
    ImGui::SameLine();
    ImGui::BeginGroup();
    const char* st = "Готов";
    switch (g_run.state.load()) { case 1: st = "Отсчёт…"; break; case 2: st = "Рисую…"; break; case 3: st = "Готово!"; break; case 4: st = "Прервано"; break; }
    char ov[96];
    if (g_run.state == 1 && running) snprintf(ov, sizeof(ov), "Старт через %d с — кликните по окну игры", g_run.cd.load());
    else snprintf(ov, sizeof(ov), "%s  %.0f%%", st, g_run.progress.load() * 100.f);
    ImGui::ProgressBar(g_run.progress, ImVec2(-1, 22 * S), ov);
    double perEv = g_cfg.pointDelayUs > 0 ? g_cfg.pointDelayUs * 1e-6 + 8e-6 : 3e-6 + (g_cfg.batchDelayUs * 1e-6) / std::max(1, g_cfg.batch);
    double secs = g_nEvents * perEv + g_nStrokes * g_cfg.downDelayUs * 1e-6 + g_passes.size() * g_cfg.colorDelayMs * 1e-3;
    ImGui::TextDisabled("Штрихов: %zu   событий: ~%zu   оценка времени: ~%d мин %02d с", g_nStrokes, g_nEvents, (int)secs / 60, (int)secs % 60);
    if (!g_msg.empty()) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1, 0.6f, 0.3f, 1), "  %s", g_msg.c_str()); }
    if (g_cap.active) ImGui::TextColored(ImVec4(0.5f, 0.8f, 1, 1), "Захват: наведите курсор на цвет и нажмите F7");
    ImGui::EndGroup();
    ImGui::EndChild();

    ImGui::End();
}

// ============================================================================
//  D3D + окно
// ============================================================================
static void createRTV() {
    ID3D11Texture2D* bb = nullptr;
    g_sc->GetBuffer(0, IID_PPV_ARGS(&bb));
    g_dev->CreateRenderTargetView(bb, nullptr, &g_rtv);
    bb->Release();
}
static void cleanupRTV() { if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; } }
static bool createDevice(HWND hWnd) {
    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60; sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hWnd; sd.SampleDesc.Count = 1; sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    D3D_FEATURE_LEVEL lv; const D3D_FEATURE_LEVEL lvs[2] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, lvs, 2, D3D11_SDK_VERSION, &sd, &g_sc, &g_dev, &lv, &g_ctx);
    if (hr == DXGI_ERROR_UNSUPPORTED)
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, lvs, 2, D3D11_SDK_VERSION, &sd, &g_sc, &g_dev, &lv, &g_ctx);
    if (FAILED(hr)) return false;
    createRTV();
    return true;
}

static LRESULT WINAPI WndProc(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (ImGui_ImplWin32_WndProcHandler(hWnd, msg, wParam, lParam)) return true;
    switch (msg) {
    case WM_SIZE:
        if (wParam == SIZE_MINIMIZED) return 0;
        g_resizeW = LOWORD(lParam); g_resizeH = HIWORD(lParam);
        return 0;
    case WM_SYSCOMMAND:
        if ((wParam & 0xfff0) == SC_KEYMENU) return 0;
        break;
    case WM_DROPFILES: {
        wchar_t path[MAX_PATH * 4];
        if (DragQueryFileW((HDROP)wParam, 0, path, (UINT)(sizeof(path) / sizeof(path[0])))) {
            if (!loadImage(path)) g_msg = "Не удалось загрузить файл"; else g_msg.clear();
        }
        DragFinish((HDROP)wParam);
        return 0;
    }
    case WM_APP_STATE:
        if (wParam == 1) { ovSuppress(true); if (g_cfg.minimize) ShowWindow(hWnd, SW_MINIMIZE); }
        else { ShowWindow(hWnd, SW_RESTORE); ovSuppress(false); }
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hWnd, msg, wParam, lParam);
}

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int) {
    ImGui_ImplWin32_EnableDpiAwareness();
    g_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY));

    WNDCLASSEXW wc = {sizeof(wc), CS_CLASSDC, WndProc, 0, 0, hInst, nullptr, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"OverchessAutoDrawWnd", nullptr};
    RegisterClassExW(&wc);
    WNDCLASSEXW ow = {sizeof(ow), 0, OvProc, 0, 0, hInst, nullptr, LoadCursor(nullptr, IDC_ARROW), nullptr, nullptr, L"OverchessAutoDrawOverlay", nullptr};
    RegisterClassExW(&ow);

    int sw = GetSystemMetrics(SM_CXSCREEN), sh = GetSystemMetrics(SM_CYSCREEN);
    int W = std::min((int)(1320 * g_scale), sw - 40), H = std::min((int)(840 * g_scale), sh - 80);
    g_hwnd = CreateWindowW(wc.lpszClassName, L"Overchess AutoDraw", WS_OVERLAPPEDWINDOW, (sw - W) / 2, (sh - H) / 2 - 20, W, H, nullptr, nullptr, hInst, nullptr);
    DragAcceptFiles(g_hwnd, TRUE);

    if (!createDevice(g_hwnd)) {
        MessageBoxW(nullptr, L"Не удалось создать устройство DirectX 11.", L"Overchess AutoDraw", MB_ICONERROR);
        return 1;
    }
    g_ov = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                           ow.lpszClassName, L"", WS_POPUP, 0, 0, 100, 100, nullptr, nullptr, hInst, nullptr);

    ShowWindow(g_hwnd, SW_SHOWDEFAULT);
    UpdateWindow(g_hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    const wchar_t* fontPaths[] = {L"C:\\Windows\\Fonts\\segoeui.ttf", L"C:\\Windows\\Fonts\\arial.ttf"};
    bool fontOk = false;
    for (auto fp : fontPaths) {
        if (GetFileAttributesW(fp) == INVALID_FILE_ATTRIBUTES) continue;
        std::string u = w2u(fp);
        if (io.Fonts->AddFontFromFileTTF(u.c_str(), 17.f * g_scale, nullptr, io.Fonts->GetGlyphRangesCyrillic())) { fontOk = true; break; }
    }
    if (!fontOk) io.Fonts->AddFontDefault();
    setupStyle(g_scale);
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);

    defaultPalette();
    loadSettings();
    if (!g_lastImage.empty()) loadImage(u2w(g_lastImage));
    ovApply();

    bool done = false;
    while (!done) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg); DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) done = true;
        }
        if (done) break;
        pollHotkeys();
        pollCapture();
        if (IsIconic(g_hwnd)) { Sleep(15); continue; }
        if (g_occluded && g_sc->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED) { Sleep(10); continue; }
        g_occluded = false;
        if (g_resizeW != 0 && g_resizeH != 0) {
            cleanupRTV();
            g_sc->ResizeBuffers(0, g_resizeW, g_resizeH, DXGI_FORMAT_UNKNOWN, 0);
            g_resizeW = g_resizeH = 0;
            createRTV();
        }
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        drawUI();
        ImGui::Render();
        const float clear[4] = {0.067f, 0.074f, 0.098f, 1.f};
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        HRESULT hr = g_sc->Present(1, 0);
        g_occluded = (hr == DXGI_STATUS_OCCLUDED);
    }

    g_run.abort = true;
    if (g_run.th.joinable()) g_run.th.join();
    saveSettings();
    if (g_texRes) g_texRes->Release();
    if (g_texAdj) g_texAdj->Release();
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    cleanupRTV();
    if (g_sc) g_sc->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    DestroyWindow(g_ov);
    DestroyWindow(g_hwnd);
    UnregisterClassW(wc.lpszClassName, hInst);
    UnregisterClassW(ow.lpszClassName, hInst);
    return 0;
}

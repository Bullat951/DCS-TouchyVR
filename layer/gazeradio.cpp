// GazeRadio: OpenXR API layer that draws the DCS radio menu as a gaze-operated radial.
// The render thread only uploads finished pixels and submits quads; UDP and drawing
// happen on a worker thread.
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmsystem.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <d2d1.h>
#include <dwrite.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr.h>
#include <openxr_platform.h>
#include <openxr_loader_negotiation.h>

using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;

static const char* const kLayerName = "XR_APILAYER_NOVENDOR_gazeradio";
static HMODULE g_module;
static constexpr int W = 1536, H = 1024, CUR = 64;
static constexpr float MID_X = W / 2.f, MID_Y = H / 2.f;
static constexpr float R_IN = 120, R_OUT = 290, R_LABEL = 322;
static constexpr float PI = 3.14159265f;
static constexpr int CDU_W = 1000, CDU_H = 1180;
struct CduKey { const wchar_t* label; float x, y, w, h; int cmd, val, arg; };
static const CduKey kKeys[] = {
#include "cdu_keys.inc"
};
struct TouchPoint { const char* name; const wchar_t* label; XrVector3f at; char kind; XrVector3f flip; }; // cockpit model axes: x right, y up, z back
static const TouchPoint kTouch[] = {
#include "touch_points.inc"
#include "touch_points_f18.inc"
#include "touch_points_f16.inc"
#include "touch_points_jf17.inc"
};
static constexpr int kTouchCount = (int)(sizeof kTouch / sizeof kTouch[0]);
enum { NO_PLANE, A10, F18, F16, JF17, PLANE_COUNT };        // as cdu.lua numbers them
static const char* const kPlaneName[PLANE_COUNT] = {"", "A-10C II", "F/A-18C", "F-16C", "JF-17"};
static constexpr TouchPoint kOnlyA10[] = {
#include "touch_points.inc"
};
static constexpr TouchPoint kOnlyF18[] = {
#include "touch_points_f18.inc"
};
static constexpr TouchPoint kOnlyF16[] = {
#include "touch_points_f16.inc"
};
template <size_t N> static constexpr int countOf(const TouchPoint (&)[N]) { return (int)N; }
// each aircraft's controls in kTouch run from its own entry to the next one's
static constexpr int kPlaneAt[PLANE_COUNT + 1] = {0, 0, countOf(kOnlyA10), countOf(kOnlyA10) + countOf(kOnlyF18), countOf(kOnlyA10) + countOf(kOnlyF18) + countOf(kOnlyF16), kTouchCount};
static constexpr int LABEL_W = 1000, LABEL_H = 90;
static constexpr int kKeyCount = (int)(sizeof kKeys / sizeof kKeys[0]);

static std::wstring dllDir() {
    wchar_t p[MAX_PATH]{};
    GetModuleFileNameW(g_module, p, MAX_PATH);
    std::wstring s(p);
    return s.substr(0, s.find_last_of(L"\\/") + 1);
}

static void Log(const char* fmt, ...) {
    static std::mutex m;
    std::lock_guard<std::mutex> l(m);
    static FILE* f = [] { // the previous run's log stays as gazeradio-old.log
        std::wstring p = dllDir() + L"gazeradio.log";
        MoveFileExW(p.c_str(), (dllDir() + L"gazeradio-old.log").c_str(), MOVEFILE_REPLACE_EXISTING);
        return _wfsopen(p.c_str(), L"w", _SH_DENYNO);
    }();
    if (!f) return;
    SYSTEMTIME t; GetLocalTime(&t);
    fprintf(f, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a);
    fputc('\n', f); fflush(f);
}

// ---- config -----------------------------------------------------------------
struct Config {
    float distance = 1.2f, width = 0.93f, pitchOffset = 0.f, opacity = 0.82f;
    bool mouseClick = false;
    bool probe = false, perf = false;
    int slim = 0;                                      // 1 = halve textures from 4096 pixels, 2 = from 2048
    bool touch = false, touchTest = false;             // operate the cockpit; test = show all markers, press nothing
    bool cdu = true, cduGesture = true, cduSound = true;
    float cduDistance = 0.45f, cduWidth = 0.30f, handOpacity = 0.85f;
    bool hand = true;
    bool placed = false;                               // the panel has been dragged somewhere
    XrPosef place{{0, 0, 0, 1}, {0, 0, 0}};            // relative to the space DCS renders in
    int hotkey = 0; bool hkCtrl = false, hkShift = false, hkAlt = false;
};
static Config g_cfg;
// "ctrl+shift+alt+c", "f13", ...
static void parseHotkey(std::wstring t) {
    g_cfg.hotkey = 0; g_cfg.hkCtrl = g_cfg.hkShift = g_cfg.hkAlt = false;
    for (auto& c : t) c = towupper(c);
    size_t p = 0;
    while (p <= t.size()) {
        size_t e = std::min(t.find(L'+', p), t.size());
        std::wstring k = t.substr(p, e - p);
        p = e + 1;
        if (k == L"CTRL") g_cfg.hkCtrl = true;
        else if (k == L"SHIFT") g_cfg.hkShift = true;
        else if (k == L"ALT") g_cfg.hkAlt = true;
        else if (k.size() == 1 && iswalnum(k[0])) g_cfg.hotkey = k[0];
        else if (k.size() > 1 && k[0] == L'F') { int n = _wtoi(k.c_str() + 1); if (n >= 1 && n <= 24) g_cfg.hotkey = VK_F1 + n - 1; }
    }
}
static bool hotkeyDown() {
    auto d = [](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; };
    return g_cfg.hotkey && d(g_cfg.hotkey) && d(VK_CONTROL) == g_cfg.hkCtrl && d(VK_SHIFT) == g_cfg.hkShift && d(VK_MENU) == g_cfg.hkAlt;
}
static void loadConfig() {
    std::wstring ini = dllDir() + L"gazeradio.ini";
    const wchar_t* sec = L"radial";
    auto num = [&](const wchar_t* k, float d, float lo, float hi) {
        wchar_t b[64]{};
        GetPrivateProfileStringW(sec, k, L"", b, 64, ini.c_str());
        wchar_t* e = nullptr;
        float v = wcstof(b, &e);
        return (e == b || !std::isfinite(v)) ? d : std::clamp(v, lo, hi);
    };
    g_cfg.distance = num(L"distance_m", 1.2f, 0.4f, 5.f);
    g_cfg.width = num(L"width_m", 0.93f, 0.2f, 4.f);
    g_cfg.pitchOffset = num(L"pitch_offset_deg", 0.f, -40.f, 40.f) * PI / 180;
    g_cfg.opacity = num(L"opacity", 0.82f, 0.2f, 1.f);
    g_cfg.mouseClick = num(L"mouse_click", 0.f, 0.f, 1.f) > 0.5f;
    sec = L"cdu";
    g_cfg.cdu = num(L"enabled", 1.f, 0.f, 1.f) > 0.5f;
    g_cfg.cduGesture = num(L"gesture", 1.f, 0.f, 1.f) > 0.5f;
    g_cfg.cduSound = num(L"sound", 1.f, 0.f, 1.f) > 0.5f;
    g_cfg.cduDistance = num(L"distance_m", 0.45f, 0.25f, 1.f);
    g_cfg.cduWidth = num(L"width_m", 0.30f, 0.15f, 0.8f);
    g_cfg.hand = num(L"hand", 1.f, 0.f, 1.f) > 0.5f;
    g_cfg.handOpacity = num(L"hand_opacity", 0.85f, 0.2f, 1.f);
    wchar_t pl[200]{};
    GetPrivateProfileStringW(L"cdu", L"place", L"", pl, 200, ini.c_str());
    XrPosef& t = g_cfg.place;
    g_cfg.placed = swscanf_s(pl, L"%f %f %f %f %f %f %f", &t.position.x, &t.position.y, &t.position.z,
                             &t.orientation.x, &t.orientation.y, &t.orientation.z, &t.orientation.w) == 7;
    float norm = sqrtf(t.orientation.x * t.orientation.x + t.orientation.y * t.orientation.y + t.orientation.z * t.orientation.z + t.orientation.w * t.orientation.w);
    if (g_cfg.placed && !(fabsf(norm - 1) < 0.01f)) g_cfg.placed = false;
    wchar_t hk[64]{};
    GetPrivateProfileStringW(L"cdu", L"toggle_key", L"ctrl+shift+alt+c", hk, 64, ini.c_str());
    parseHotkey(hk);
    g_cfg.touchTest = GetPrivateProfileIntW(L"touch", L"test", 0, ini.c_str()) != 0;
    g_cfg.touch = !g_cfg.touchTest && GetPrivateProfileIntW(L"touch", L"enabled", 0, ini.c_str()) != 0;
    g_cfg.probe = GetPrivateProfileIntW(L"probe", L"enabled", 0, ini.c_str()) == 1;
    g_cfg.perf = GetPrivateProfileIntW(L"perf", L"enabled", 0, ini.c_str()) == 1;
    g_cfg.slim = std::clamp((int)GetPrivateProfileIntW(L"slim", L"level", 0, ini.c_str()), 0, 2);
}

// ---- math -------------------------------------------------------------------
static XrVector3f operator+(XrVector3f a, XrVector3f b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
static XrVector3f operator-(XrVector3f a, XrVector3f b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
static XrVector3f operator*(XrVector3f a, float s) { return {a.x * s, a.y * s, a.z * s}; }
static XrVector3f cross(XrVector3f a, XrVector3f b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
static XrVector3f rotate(XrQuaternionf q, XrVector3f v) {
    XrVector3f u{q.x, q.y, q.z}, t = cross(u, v) * 2.f;
    return v + t * q.w + cross(u, t);
}
static XrQuaternionf conj(XrQuaternionf q) { return {-q.x, -q.y, -q.z, q.w}; }

// ---- menu model -------------------------------------------------------------
struct Item { bool used = false; uint32_t color = 0xffffff; std::wstring text; };
struct Menu {
    bool open = false;
    uint32_t rev = 0;
    std::wstring caption;
    Item items[13];
};

static std::wstring widen(const std::string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}
static std::vector<std::string> split(const std::string& s, char c, size_t maxParts) {
    std::vector<std::string> v;
    size_t p = 0;
    while (v.size() + 1 < maxParts) {
        size_t e = s.find(c, p);
        if (e == std::string::npos) break;
        v.push_back(s.substr(p, e - p));
        p = e + 1;
    }
    v.push_back(s.substr(p));
    return v;
}
static bool parseMenu(const std::string& pkt, Menu& m) {
    auto lines = split(pkt, '\n', 32);
    auto h = split(lines[0], '\t', 5);
    if (h.size() != 5 || h[0] != "GR1") return false;
    m = Menu{};
    m.rev = strtoul(h[2].c_str(), nullptr, 10);
    m.open = h[3] == "1";
    m.caption = widen(h[4]);
    for (size_t i = 1; i < lines.size(); i++) {
        auto c = split(lines[i], '\t', 3);
        if (c.size() != 3) continue;
        int k = atoi(c[0].c_str());
        if (k < 1 || k > 12) continue;
        m.items[k] = {true, (uint32_t)strtoul(c[1].c_str(), nullptr, 16) & 0xffffff, widen(c[2])};
    }
    return true;
}

// ---- drawing (worker thread, CPU) -------------------------------------------
class Painter {
    ComPtr<ID2D1Factory> d2d; ComPtr<IDWriteFactory> dw; ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmap> bmp; ComPtr<ID2D1RenderTarget> rt; ComPtr<ID2D1SolidColorBrush> br;
    ComPtr<IDWriteTextFormat> fLabel, fLabelBold, fNum, fCenter, fMono, fKey, fKeySmall;

    void color(uint32_t rgb, float a) {
        br->SetColor(D2D1::ColorF(rgb, a));
    }
    static D2D1_POINT_2F polar(float deg, float r) {
        float a = deg * PI / 180;
        return {MID_X + r * sinf(a), MID_Y - r * cosf(a)};
    }
    void slice(float deg, uint32_t rgb, float a, bool outline) {
        ComPtr<ID2D1PathGeometry> g; ComPtr<ID2D1GeometrySink> s;
        if (FAILED(d2d->CreatePathGeometry(&g)) || FAILED(g->Open(&s))) return;
        float a0 = deg - 14, a1 = deg + 14;
        s->BeginFigure(polar(a0, R_IN), D2D1_FIGURE_BEGIN_FILLED);
        s->AddLine(polar(a0, R_OUT));
        s->AddArc(D2D1::ArcSegment(polar(a1, R_OUT), {R_OUT, R_OUT}, 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine(polar(a1, R_IN));
        s->AddArc(D2D1::ArcSegment(polar(a0, R_IN), {R_IN, R_IN}, 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        color(rgb, a);
        rt->FillGeometry(g.Get(), br.Get());
        if (outline) { color(0xffffff, 0.9f); rt->DrawGeometry(g.Get(), br.Get(), 3); }
    }
    void text(const std::wstring& t, IDWriteTextFormat* f, D2D1_RECT_F box, DWRITE_TEXT_ALIGNMENT al, uint32_t rgb, bool plate, bool hot) {
        ComPtr<IDWriteTextLayout> lay;
        if (FAILED(dw->CreateTextLayout(t.c_str(), (UINT32)t.size(), f, box.right - box.left, box.bottom - box.top, &lay))) return;
        lay->SetTextAlignment(al);
        lay->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        DWRITE_TRIMMING tr{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        ComPtr<IDWriteInlineObject> dots;
        if (SUCCEEDED(dw->CreateEllipsisTrimmingSign(f, &dots))) lay->SetTrimming(&tr, dots.Get());
        if (plate) {
            DWRITE_TEXT_METRICS m{};
            lay->GetMetrics(&m);
            float x = box.left + m.left, y = box.top + m.top;
            float ph = std::min(m.height, box.bottom - box.top);
            y = std::max(y, box.top);
            D2D1_ROUNDED_RECT r{{x - 14, y - 7, x + m.width + 14, y + ph + 7}, 12, 12};
            color(hot ? 0xffb000 : 0x0b1016, hot ? 1.f : g_cfg.opacity);
            rt->FillRoundedRectangle(r, br.Get());
        }
        color(rgb, 1);
        rt->DrawTextLayout({box.left, box.top}, lay.Get(), br.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    ComPtr<IDWriteTextFormat> font(float size, DWRITE_FONT_WEIGHT w, const wchar_t* face = L"Segoe UI") {
        ComPtr<IDWriteTextFormat> f;
        dw->CreateTextFormat(face, nullptr, w, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
        return f;
    }
    bool copyOut(IWICBitmap* b, int w, int h, std::vector<uint8_t>& px) {
        px.resize((size_t)w * h * 4);
        return SUCCEEDED(b->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()));
    }
    bool target(int w, int h, ComPtr<IWICBitmap>& b, ComPtr<ID2D1RenderTarget>& r) {
        if (FAILED(wic->CreateBitmap(w, h, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad, &b))) return false;
        auto p = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_SOFTWARE,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), 96, 96);
        if (FAILED(d2d->CreateWicBitmapRenderTarget(b.Get(), p, &r))) return false;
        r->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
        return true;
    }
public:
    bool init(int w, int h) {
        if (FAILED(D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, d2d.GetAddressOf()))) return false;
        if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory), (IUnknown**)dw.GetAddressOf()))) return false;
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
        if (!target(w, h, bmp, rt)) return false;
        if (FAILED(rt->CreateSolidColorBrush(D2D1::ColorF(0), &br))) return false;
        fLabel = font(32, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        fLabelBold = font(34, DWRITE_FONT_WEIGHT_BOLD);
        fNum = font(38, DWRITE_FONT_WEIGHT_BOLD);
        fCenter = font(28, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        fMono = font(37, DWRITE_FONT_WEIGHT_BOLD, L"Consolas");
        fKey = font(38, DWRITE_FONT_WEIGHT_BOLD);
        fKeySmall = font(27, DWRITE_FONT_WEIGHT_BOLD);
        return fLabel && fLabelBold && fNum && fCenter && fMono && fKey && fKeySmall;
    }
    bool label(const std::wstring& t, std::vector<uint8_t>& px) {
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0));
        color(0x101316, 0.92f);
        rt->FillRoundedRectangle({{0, 0, LABEL_W, LABEL_H}, 20, 20}, br.Get());
        text(t, fKey.Get(), {16, 4, LABEL_W - 16, LABEL_H - 4}, DWRITE_TEXT_ALIGNMENT_CENTER, 0xffd27a, false, false);
        return SUCCEEDED(rt->EndDraw()) && copyOut(bmp.Get(), LABEL_W, LABEL_H, px);
    }
    bool cdu(const std::vector<std::wstring>& rows, bool live, int hover, int pressed, int bar, std::vector<uint8_t>& px) {
        const auto mid = DWRITE_TEXT_ALIGNMENT_CENTER;
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0));
        color(0x24282d, 0.97f);
        rt->FillRoundedRectangle({{0, 0, CDU_W, CDU_H}, 26, 26}, br.Get());
        color(0x030604, 1);
        rt->FillRoundedRectangle({{108, 62, 892, 486}, 8, 8}, br.Get());
        color(bar == 2 ? 0xffb000 : 0x343b42, 1);       // title bar: the handle for moving the panel
        rt->FillRoundedRectangle({{112, 8, 888, 52}, 12, 12}, br.Get());
        color(bar ? 0xffb000 : 0x59626b, 1);
        rt->DrawRoundedRectangle({{112, 8, 888, 52}, 12, 12}, br.Get(), bar ? 5.f : 2.f);
        text(bar == 2 ? L"LET GO TO PLACE" : L"CDU  •  PINCH TO MOVE", fKeySmall.Get(), {112, 6, 888, 52}, mid, bar == 2 ? 0x000000 : 0xb4bdc6, false, false);
        const float cw = 32, ch = 41;
        for (size_t r = 0; r < rows.size() && r < 10; r++)
            for (size_t c = 0; c < rows[r].size() && c < 24; c++) {
                if (rows[r][c] == L' ') continue;
                float x = 116 + c * cw, y = 69 + r * ch;
                text(std::wstring(1, rows[r][c]), fMono.Get(), {x - 8, y - 4, x + cw + 8, y + ch + 4}, mid, live ? 0x7dff9a : 0x35593f, false, false);
            }
        if (!live) text(L"NO DATA", fKey.Get(), {300, 240, 700, 310}, mid, 0xffb000, true, false);
        // one plate per key group: system, page, numbers, letters (L-shaped with Y Z), edit, rockers
        static const D2D1_RECT_F plates[] = {{18, 498, 730, 610}, {770, 498, 982, 610}, {18, 632, 330, 1038},
                                             {370, 632, 982, 1038}, {370, 1030, 582, 1170}, {18, 1058, 330, 1170}, {600, 1058, 982, 1170}};
        color(0x4b545d, 1);
        for (auto r : plates) rt->FillRoundedRectangle({{r.left - 2, r.top - 2, r.right + 2, r.bottom + 2}, 16, 16}, br.Get());
        rt->FillRectangle({368, 1000, 584, 1060}, br.Get());
        color(0x15181b, 1);
        for (auto r : plates) rt->FillRoundedRectangle({r, 14, 14}, br.Get());
        rt->FillRectangle({370, 1010, 582, 1060}, br.Get());
        for (int i = 0; i < kKeyCount; i++) {
            const CduKey& k = kKeys[i];
            bool compass = !k.label[1] && wcschr(L"NESW", k.label[0]);
            bool down = i == pressed, near_ = i == hover;
            D2D1_ROUNDED_RECT r{{k.x, k.y, k.x + k.w, k.y + k.h}, 12, 12};
            color(down ? 0xffb000 : compass ? (near_ ? 0x2f8fd0 : 0x1c659b) : near_ ? 0x5a6670 : 0x3a4148, 1);
            rt->FillRoundedRectangle(r, br.Get());
            color(near_ || down ? 0xffb000 : 0x59626b, 1);
            rt->DrawRoundedRectangle(r, br.Get(), near_ || down ? 5.f : 2.f);
            text(k.label, wcslen(k.label) > 2 ? fKeySmall.Get() : fKey.Get(), {k.x - 6, k.y, k.x + k.w + 6, k.y + k.h}, mid, down ? 0x000000 : 0xffffff, false, false);
        }
        return SUCCEEDED(rt->EndDraw()) && copyOut(bmp.Get(), CDU_W, CDU_H, px);
    }
    bool menu(const Menu& m, int hot, std::vector<uint8_t>& px) {
        rt->BeginDraw();
        rt->Clear(D2D1::ColorF(0, 0));
        for (int k = 1; k <= 12; k++) {
            const Item& it = m.items[k];
            float deg = k * 30.f;
            bool h = it.used && k == hot;
            slice(deg, h ? 0xffb000 : it.used ? 0x1d2a38 : 0x0b1016, h ? 1.f : it.used ? g_cfg.opacity : 0.3f, h);
            if (!it.used) continue;
            uint32_t col = h ? 0x000000 : it.color;
            auto c = polar(deg, (R_IN + R_OUT) / 2);
            text(L"F" + std::to_wstring(k), fNum.Get(), {c.x - 50, c.y - 30, c.x + 50, c.y + 30}, DWRITE_TEXT_ALIGNMENT_CENTER, col, false, false);
            auto p = polar(deg, R_LABEL);
            D2D1_RECT_F box; DWRITE_TEXT_ALIGNMENT al;
            if (k == 12 || k == 6) {
                float y = MID_Y + (k == 12 ? -1 : 1) * (R_LABEL + 38);
                box = {MID_X - 300, y - 46, MID_X + 300, y + 46}; al = DWRITE_TEXT_ALIGNMENT_CENTER;
            } else if (k < 6) {
                box = {p.x + 14, p.y - 46, W - 20.f, p.y + 46}; al = DWRITE_TEXT_ALIGNMENT_LEADING;
            } else {
                box = {20.f, p.y - 46, p.x - 14, p.y + 46}; al = DWRITE_TEXT_ALIGNMENT_TRAILING;
            }
            text(it.text, h ? fLabelBold.Get() : fLabel.Get(), box, al, col, true, h);
        }
        color(0x0b1016, g_cfg.opacity);
        rt->FillEllipse({{MID_X, MID_Y}, R_IN - 8, R_IN - 8}, br.Get());
        // deepest part of the "Main. ATC. Batumi" breadcrumb
        std::wstring cap = m.caption;
        size_t d = cap.rfind(L". ");
        if (d != std::wstring::npos && d + 2 < cap.size()) cap = cap.substr(d + 2);
        text(cap, fCenter.Get(), {MID_X - 92, MID_Y - 62, MID_X + 92, MID_Y + 62}, DWRITE_TEXT_ALIGNMENT_CENTER, 0xffffff, false, false);
        return SUCCEEDED(rt->EndDraw()) && copyOut(bmp.Get(), W, H, px);
    }
    bool cursor(std::vector<uint8_t>& px) {
        ComPtr<IWICBitmap> b; ComPtr<ID2D1RenderTarget> r; ComPtr<ID2D1SolidColorBrush> c;
        if (!target(CUR, CUR, b, r) || FAILED(r->CreateSolidColorBrush(D2D1::ColorF(0xffffff), &c))) return false;
        r->BeginDraw();
        r->Clear(D2D1::ColorF(0, 0));
        r->FillEllipse({{CUR / 2.f, CUR / 2.f}, 12, 12}, c.Get());
        c->SetColor(D2D1::ColorF(0x000000));
        r->DrawEllipse({{CUR / 2.f, CUR / 2.f}, 15, 15}, c.Get(), 5);
        return SUCCEEDED(r->EndDraw()) && copyOut(b.Get(), CUR, CUR, px);
    }
};

// A short key click, built once: 8 ms decaying tick, 16-bit mono WAV in memory.
static void playClick() {
    static const std::vector<uint8_t> wav = [] {
        const uint32_t rate = 22050, n = rate / 40, bytes = n * 2;
        std::vector<uint8_t> v(44 + bytes);
        auto u32 = [&](size_t o, uint32_t x) { memcpy(&v[o], &x, 4); };
        auto u16 = [&](size_t o, uint16_t x) { memcpy(&v[o], &x, 2); };
        memcpy(&v[0], "RIFF", 4); u32(4, 36 + bytes); memcpy(&v[8], "WAVEfmt ", 8);
        u32(16, 16); u16(20, 1); u16(22, 1); u32(24, rate); u32(28, rate * 2); u16(32, 2); u16(34, 16);
        memcpy(&v[36], "data", 4); u32(40, bytes);
        for (uint32_t i = 0; i < n; i++) {
            float t = (float)i / rate;
            u16(44 + i * 2, (uint16_t)(int16_t)(12000 * expf(-t * 350) * sinf(2 * PI * 1800 * t)));
        }
        return v;
    }();
    PlaySoundW((LPCWSTR)wav.data(), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

// ---- worker: UDP + painting --------------------------------------------------
#include "perf.inc"
#include "hud.inc"

struct Worker {
    std::thread th;
    std::atomic<bool> stop{false};
    bool rgba = false;                   // runtime wants RGBA; painter makes BGRA
    void order(std::vector<uint8_t>& px) const {
        if (rgba) for (size_t i = 0; i + 3 < px.size(); i += 4) std::swap(px[i], px[i + 2]);
    }
    std::mutex mx;                       // guards everything below
    Menu menu;
    Clock::time_point lastRx{};
    int hot = 0;
    int click = 0; uint32_t clickRev = 0;
    std::vector<uint8_t> pixels, cursorPx;
    uint32_t pixelsRev = 0;              // menu revision the latest image shows
    bool fresh = false;
    // CDU
    std::vector<std::wstring> cduRows;
    int plane = NO_PLANE; bool cduOpen = false, cduFresh = false, wantClick = false;
    Clock::time_point cduRx{};
    int cduHover = -1, cduPressed = -1;  // key indexes
    int cduBar = 0;                      // title bar: 1 hand near, 2 being dragged
    std::string savePlace;               // written to the ini by the worker
    uint32_t cduPressId = 0;             // changes with every new press
    std::vector<uint8_t> cduPixels;
    // touch alignment
    bool touchWant = false, labelFresh = false;
    std::wstring touchLabel; std::vector<uint8_t> labelPx;
    struct TouchOut { uint32_t id = 0; int control = -1, step = 0; bool pull = false; };  // per hand; control -1 = nothing held
    TouchOut touchOut[2];
    float cam[20]{}; uint32_t camSeq = 0;     // two camera poses (position, forward, up), speed, custom IPD in mm

    void start() { stop = false; th = std::thread([this] { run(); }); }
    void join() { stop = true; if (th.joinable()) th.join(); }

    void run() {
        HRESULT co = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        WSADATA wd;
        if (WSAStartup(MAKEWORD(2, 2), &wd) == 0) { loop(); WSACleanup(); }
        if (SUCCEEDED(co)) CoUninitialize();
    }
    void loop() {
        SOCKET rx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP), tx = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(47811);
        sockaddr_in to = a; to.sin_port = htons(47812);
        if (bind(rx, (sockaddr*)&a, sizeof a) != 0) {
            Log("cannot bind UDP 47811 (%d); radial disabled", WSAGetLastError());
            closesocket(rx); closesocket(tx); return;
        }
        {
            Painter p;
            std::vector<uint8_t> px;
            if (!p.init(W, H) || !p.cursor(px)) Log("painter init failed; radial disabled");
            else {
                order(px);
                { std::lock_guard<std::mutex> l(mx); cursorPx = std::move(px); }
                Painter c;
                bool cduOk = g_cfg.cdu && c.init(CDU_W, CDU_H);
                Painter lp;
                labelPainter = (g_cfg.touch || g_cfg.touchTest) && lp.init(LABEL_W, LABEL_H) ? &lp : nullptr;
                Log("worker ready");
                serve(rx, tx, to, p, cduOk ? &c : nullptr);
                PlaySoundW(nullptr, nullptr, 0);
            }
        }
        closesocket(rx); closesocket(tx);
    }
    void readCdu(const std::string& pkt) {
        auto l = split(pkt, '\n', 11);
        std::lock_guard<std::mutex> g(mx);
        plane = l[0].size() == 5 && l[0][4] > '0' && l[0][4] < '0' + PLANE_COUNT ? l[0][4] - '0' : NO_PLANE;
        cduRx = Clock::now();
        if (l.size() == 11) {
            cduRows.clear();
            for (size_t i = 1; i < 11; i++) cduRows.push_back(widen(l[i]));
        }
    }
    Painter* labelPainter = nullptr;
    void readCamera(const std::string& pkt) {
        float v[20]; const char* p = pkt.c_str() + 4; char* e;
        for (float& f : v) { f = strtof(p, &e); if (e == p || !std::isfinite(f)) return; p = e; }
        std::lock_guard<std::mutex> g(mx);
        memcpy(cam, v, sizeof cam); camSeq++;
        float a = strtof(p, &e); g_perf.speed = v[18]; g_perf.agl = e == p ? -1.f : a; // extra fields, only for the probe
        if (e != p) { p = e; float up = strtof(p, &e); if (e != p) g_perf.look = asinf(std::clamp(up, -1.f, 1.f)) * 180 / PI; }
    }
    std::wstring shownLabel; Clock::time_point lastTouch{}; bool touchSent = false;
    TouchOut sentTouch[2]; Clock::time_point sentAt[2]{};
    void serveTouch(SOCKET tx, sockaddr_in to) {
        if (!labelPainter) return;
        std::wstring t; bool want; TouchOut o[2];
        { std::lock_guard<std::mutex> l(mx); t = touchLabel; want = touchWant; o[0] = touchOut[0]; o[1] = touchOut[1]; }
        auto now = Clock::now();
        to.sin_port = htons(47813);
        for (int h = 0; h < 2; h++) {
            auto tell = [&](const TouchOut& x, int on) {
                char b[120]; const TouchPoint& p = kTouch[x.control];
                int n = p.kind == 'K' || p.kind == 'P' ? snprintf(b, sizeof b, "TR1 %u %s %d %d %d", x.id, p.name, x.step, on, x.pull ? 1 : 0)
                      : p.kind == 'S' || p.kind == 'T' ? snprintf(b, sizeof b, "TS1 %u %s %d %d", x.id, p.name, x.step, on) : snprintf(b, sizeof b, "TP1 %u %s %d", x.id, p.name, on);
                sendto(tx, b, n, 0, (const sockaddr*)&to, sizeof to);
            };
            TouchOut& was = sentTouch[h];
            if (was.control >= 0 && (o[h].control < 0 || o[h].id != was.id)) { tell(was, 0); was.control = -1; }
            if (o[h].control >= 0 && (was.control < 0 || was.step != o[h].step || was.pull != o[h].pull || now - sentAt[h] > std::chrono::milliseconds(50))) {
                tell(o[h], 1); was = o[h]; sentAt[h] = now;
            }
        }
        if (want != touchSent || (want && now - lastTouch > std::chrono::milliseconds(250))) {
            touchSent = want; lastTouch = now;
            to.sin_port = htons(47813);
            sendto(tx, want ? "CT1 1" : "CT1 0", 5, 0, (const sockaddr*)&to, sizeof to);
        }
        if (t.empty() || t == shownLabel) return;
        std::vector<uint8_t> px;
        if (labelPainter->label(t, px)) { order(px); std::lock_guard<std::mutex> l(mx); labelPx.swap(px); labelFresh = true; }
        shownLabel = t;
    }
    struct CduLink {
        uint32_t id = 0; int key = -1; bool open = false; std::string shown;
        Clock::time_point lastView{}, lastHold{};
    } cl;
    void serveCdu(SOCKET tx, sockaddr_in to, Painter& p) {
        to.sin_port = htons(47813);
        auto send_ = [&](const char* fmt, auto... a) {
            char o[80]; int n = snprintf(o, sizeof o, fmt, a...);
            sendto(tx, o, n, 0, (const sockaddr*)&to, sizeof to);
        };
        auto sendKey = [&](int down) { const CduKey& k = kKeys[cl.key]; send_("CP1 %u %d %d %d %d", cl.id, k.cmd, k.val, k.arg, down); };
        std::vector<std::wstring> rows; bool open, live, click; int hover, pressed, bar; uint32_t id; std::string place;
        auto now = Clock::now();
        {
            std::lock_guard<std::mutex> l(mx);
            rows = cduRows; open = cduOpen; hover = cduHover; pressed = cduPressed; id = cduPressId; bar = cduBar; place.swap(savePlace);
            click = wantClick; wantClick = false;
            live = plane == A10 && now - cduRx < std::chrono::milliseconds(2000);
        }
        if (click && g_cfg.cduSound) playClick();
        if (!place.empty()) {
            bool ok = WritePrivateProfileStringW(L"cdu", L"place", widen(place).c_str(), (dllDir() + L"gazeradio.ini").c_str());
            Log("CDU place %s: %s", ok ? "saved" : "could NOT be saved", place.c_str());
        }
        if (cl.key >= 0 && (pressed != cl.key || id != cl.id)) { sendKey(0); cl.key = -1; }
        if (pressed >= 0 && cl.key < 0 && id != cl.id && kKeys[pressed].cmd > 0) {
            cl.id = id; cl.key = pressed; cl.lastHold = now; sendKey(1);
        } else if (cl.key >= 0 && now - cl.lastHold > std::chrono::milliseconds(50)) { cl.lastHold = now; sendKey(1); }
        if (open != cl.open || (open && now - cl.lastView > std::chrono::milliseconds(250))) {
            cl.open = open; cl.lastView = now; send_("CV1 %d", open ? 1 : 0);
        }
        if (!open) { cl.shown.clear(); return; }
        std::string key = std::to_string(live) + "/" + std::to_string(hover) + "/" + std::to_string(pressed) + "/" + std::to_string(bar) + "/";
        for (auto& r : rows) key.append((const char*)r.data(), r.size() * sizeof(wchar_t)).push_back('|');
        if (key == cl.shown) return;
        std::vector<uint8_t> px;
        if (p.cdu(rows, live, hover, pressed, bar, px)) {
            order(px);
            std::lock_guard<std::mutex> l(mx);
            cduPixels.swap(px); cduFresh = true;
        }
        cl.shown = key;
    }
    void serve(SOCKET rx, SOCKET tx, const sockaddr_in& to, Painter& p, Painter* cduPainter) {
        std::string shownKey;
        int sentHot = -1; uint32_t sentRev = 0;
        Clock::time_point lastSend{};
        std::vector<char> buf(16384);
        while (!stop) {
            fd_set s; FD_ZERO(&s); FD_SET(rx, &s);
            timeval tv{0, 8000};
            if (select(0, &s, nullptr, nullptr, &tv) > 0) {
                int n = recv(rx, buf.data(), (int)buf.size(), 0);
                Menu m;
                std::string pkt(buf.data(), n > 0 ? n : 0);
                if (!pkt.compare(0, 4, "CD1\t")) readCdu(pkt);
                else if (!pkt.compare(0, 4, "CM1\t")) readCamera(pkt);
                else if (n > 0 && parseMenu(pkt, m)) {
                    std::lock_guard<std::mutex> l(mx);
                    if (m.open && m.rev != menu.rev) hot = 0;
                    menu = std::move(m);
                    lastRx = Clock::now();
                }
            }
            if (cduPainter) serveCdu(tx, to, *cduPainter);
            serveTouch(tx, to);
            Menu m; int h, ck; uint32_t ckRev;
            {
                std::lock_guard<std::mutex> l(mx);
                m = menu; h = hot; ck = click; ckRev = clickRev; click = 0;
            }
            if (!m.open) { sentHot = -1; continue; }
            auto now = Clock::now();
            if (h != sentHot || m.rev != sentRev || now - lastSend > std::chrono::milliseconds(100)) {
                char o[48]; int n = snprintf(o, sizeof o, "GH1 %u %d", m.rev, h);
                sendto(tx, o, n, 0, (const sockaddr*)&to, sizeof to);
                sentHot = h; sentRev = m.rev; lastSend = now;
            }
            if (ck) {
                char o[48]; int n = snprintf(o, sizeof o, "GS1 %u %d", ckRev, ck);
                sendto(tx, o, n, 0, (const sockaddr*)&to, sizeof to);
            }
            std::string key = std::to_string(m.rev) + "/" + std::to_string(h);
            for (auto& it : m.items) key += "," + std::to_string(it.color);
            if (key != shownKey) {
                std::vector<uint8_t> px;
                if (p.menu(m, h, px)) {
                    order(px);
                    std::lock_guard<std::mutex> l(mx);
                    pixels.swap(px); pixelsRev = m.rev; fresh = true;
                }
                shownKey = key;
            }
        }
    }
};

// ---- OpenXR state ------------------------------------------------------------
static PFN_xrGetInstanceProcAddr nextGIPA;
static PFN_xrCreateSession nextCreateSession;
static PFN_xrDestroySession nextDestroySession;
static PFN_xrDestroyInstance nextDestroyInstance;
static PFN_xrEndFrame nextEndFrame;
static PFN_xrWaitFrame nextWaitFrame;
static PFN_xrCreateReferenceSpace nextCreateReferenceSpace;
static PFN_xrDestroySpace nextDestroySpace;
static PFN_xrLocateSpace nextLocateSpace;
static PFN_xrEnumerateSwapchainFormats nextEnumerateSwapchainFormats;
static PFN_xrCreateSwapchain nextCreateSwapchain;
static PFN_xrDestroySwapchain nextDestroySwapchain;
static PFN_xrEnumerateSwapchainImages nextEnumerateSwapchainImages;
static PFN_xrAcquireSwapchainImage nextAcquire;
static PFN_xrWaitSwapchainImage nextWait;
static PFN_xrReleaseSwapchainImage nextRelease;
static bool g_enabled;
// optional, null when the app did not enable XR_EXT_hand_tracking
static PFN_xrGetSystemProperties nextGetSystemProperties;
static PFN_xrCreateHandTrackerEXT nextCreateHandTracker;
static PFN_xrDestroyHandTrackerEXT nextDestroyHandTracker;
static PFN_xrLocateHandJointsEXT nextLocateHandJoints;
static PFN_xrLocateViews nextLocateViews;
static std::atomic<float> g_realIpd{0};   // what the headset reports, before DCS applies its custom IPD

struct Chain {
    XrSwapchain sc = XR_NULL_HANDLE;
    std::vector<XrSwapchainImageD3D11KHR> img;
    int w = 0, h = 0;
    bool acquired = false, valid = false;
    uint32_t index = 0;

    bool create(XrSession s, int64_t fmt, int w_, int h_) {
        w = w_; h = h_;
        XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO};
        ci.usageFlags = XR_SWAPCHAIN_USAGE_SAMPLED_BIT | XR_SWAPCHAIN_USAGE_TRANSFER_DST_BIT | XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT;
        ci.format = fmt; ci.sampleCount = 1; ci.width = w; ci.height = h; ci.faceCount = 1; ci.arraySize = 1; ci.mipCount = 1;
        if (XR_FAILED(nextCreateSwapchain(s, &ci, &sc))) { sc = XR_NULL_HANDLE; return false; }
        uint32_t n = 0;
        if (XR_FAILED(nextEnumerateSwapchainImages(sc, 0, &n, nullptr))) return false;
        img.assign(n, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
        return XR_SUCCEEDED(nextEnumerateSwapchainImages(sc, n, &n, (XrSwapchainImageBaseHeader*)img.data()));
    }
    // false = runtime not ready, try again next frame
    bool upload(ID3D11DeviceContext* ctx, std::vector<uint8_t>& px) {
        if (!begin()) return false;
        ctx->UpdateSubresource(img[index].texture, 0, nullptr, px.data(), w * 4, 0);
        end();
        return true;
    }
    bool begin() {
        if (!acquired) {
            XrSwapchainImageAcquireInfo ai{XR_TYPE_SWAPCHAIN_IMAGE_ACQUIRE_INFO};
            if (XR_FAILED(nextAcquire(sc, &ai, &index))) return false;
            acquired = true;
        }
        XrSwapchainImageWaitInfo wi{XR_TYPE_SWAPCHAIN_IMAGE_WAIT_INFO};
        wi.timeout = 2'000'000; // 2 ms
        return nextWait(sc, &wi) == XR_SUCCESS;
    }
    void end() {
        XrSwapchainImageReleaseInfo ri{XR_TYPE_SWAPCHAIN_IMAGE_RELEASE_INFO};
        acquired = false;
        valid = XR_SUCCEEDED(nextRelease(sc, &ri));
    }
    void destroy() { if (sc != XR_NULL_HANDLE) nextDestroySwapchain(sc); *this = Chain{}; }
};

static float length(XrVector3f v) { return sqrtf(v.x * v.x + v.y * v.y + v.z * v.z); }
static float dot(XrVector3f a, XrVector3f b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static XrVector3f unit(XrVector3f v) { return v * (1 / std::max(length(v), 1e-6f)); }
static XrVector3f mix(XrVector3f a, XrVector3f b, float t) { return a + (b - a) * t; }
static XrQuaternionf fromAxes(XrVector3f x, XrVector3f y, XrVector3f z) {
    float t = x.x + y.y + z.z;
    if (t > 0) { float s = sqrtf(t + 1) * 2; return {(y.z - z.y) / s, (z.x - x.z) / s, (x.y - y.x) / s, s / 4}; }
    if (x.x > y.y && x.x > z.z) { float s = sqrtf(1 + x.x - y.y - z.z) * 2; return {s / 4, (y.x + x.y) / s, (z.x + x.z) / s, (y.z - z.y) / s}; }
    if (y.y > z.z) { float s = sqrtf(1 + y.y - x.x - z.z) * 2; return {(y.x + x.y) / s, s / 4, (z.y + y.z) / s, (z.x - x.z) / s}; }
    float s = sqrtf(1 + z.z - x.x - y.y) * 2; return {(z.x + x.z) / s, (z.y + y.z) / s, s / 4, (x.y - y.x) / s};
}

// ---- hands: solid 3D hands over the panel ------------------------------------
// Each hand is drawn once per eye onto a quad standing at the hand, seen by that eye only.
// The picture is projected from the eye through that quad, so depth and parallax are right.
static const char kHandShader[] = R"(
cbuffer B : register(b0) { float4 ax, ay, af, eye, light, col, org, side, fwd, arm; float4 caps[144]; float4 info[72]; };
struct V { float4 pos : SV_Position; float3 p : P; float3 n : N; float along : A; nointerpolation uint id : I; };
V vs(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
    static const uint2 corner[6] = { {0,0}, {1,0}, {1,1}, {0,0}, {1,1}, {0,1} };
    uint2 o = corner[vid % 6]; uint q = vid / 6;
    uint row = q / 16 + o.y; float lon = (q % 16 + o.x) * 6.2831853 / 16;
    float lat = (row < 5 ? row * 22.5 - 90 : (row - 5) * 22.5) * 0.01745329;
    float4 a = caps[iid * 2], b = caps[iid * 2 + 1];
    float3 d = b.xyz - a.xyz; float len = length(d);
    float3 u = len > 1e-5 ? d / len : float3(0, 0, 1);
    float3 t = normalize(cross(abs(u.y) < 0.9 ? float3(0, 1, 0) : float3(1, 0, 0), u)), bt = cross(u, t);
    float4 e = row < 5 ? a : b;
    V v; v.n = cos(lat) * (cos(lon) * t + sin(lon) * bt) + sin(lat) * u;
    v.p = e.xyz + e.w * v.n;
    v.along = dot(v.p - a.xyz, u); v.id = iid;
    float3 r = v.p - eye.xyz; float z = dot(r, af.xyz);
    v.pos = float4(dot(r, ax.xyz) * ax.w, dot(r, ay.xyz) * ay.w, (z - 0.03) * (3.0 / 2.97), z);
    return v;
}
float hash(float3 p) { p = frac(p * 0.3183099 + 0.1); p *= 17; return frac(p.x * p.y * p.z * (p.x + p.y + p.z)); }
float noise(float3 x) {
    float3 i = floor(x), f = frac(x); f = f * f * (3 - 2 * f);
    return lerp(lerp(lerp(hash(i), hash(i + float3(1,0,0)), f.x), lerp(hash(i + float3(0,1,0)), hash(i + float3(1,1,0)), f.x), f.y),
                lerp(lerp(hash(i + float3(0,0,1)), hash(i + float3(1,0,1)), f.x), lerp(hash(i + float3(0,1,1)), hash(i + float3(1,1,1)), f.x), f.y), f.z);
}
float4 ps(V v) : SV_Target {
    float3 e = normalize(eye.xyz - v.p);
    if (light.w > 0.5) { // a bubble: see-through in the middle, stronger at the rim
        float rim = 1 - saturate(dot(normalize(v.n), e)), a = saturate(col.a + 0.45 * rim * rim);
        return float4(col.rgb * a, a);
    }
    // the pieces run into each other where they face the same way; where they face each other there is a fold
    float3 own = normalize(v.n), n = 0; float sum = 0, palm = 0, fold = 0; float part = info[v.id].w;
    for (uint i = 0; i < (uint)org.w; i++) {
        float4 a = caps[i * 2], b = caps[i * 2 + 1];
        float3 pa = v.p - a.xyz, ba = b.xyz - a.xyz;
        float h = saturate(dot(pa, ba) / max(dot(ba, ba), 1e-9)); float3 w = pa - ba * h; float l = max(length(w), 1e-6);
        float d = max(l - lerp(a.w, b.w, h), 0); w /= l;
        float same = info[i].w == part || (info[i].w < 6 && part < 6) ? smoothstep(-0.1, 0.5, dot(w, own)) : 0, k = same * exp(-d / 0.0025);
        n += k * w; palm += k * dot(w, info[i].xyz); sum += k;
        fold += (1 - same) * exp(-d / 0.004);
    }
    n = normalize(n + own * 1e-3); palm /= max(sum, 1e-4);
    float3 hp = v.p - org.xyz, q = float3(dot(hp, side.xyz), dot(hp, cross(side.xyz, fwd.xyz)), dot(hp, fwd.xyz));
    float grain = noise(q * 700), blotch = noise(q * 90);
    float3 c; float shine = 0, a = col.a, relief = 0;
    if (part < 6) { // the glove: grey leather on the palm side, sage green cloth on the back, a seam between them
        float at = part < 1 ? 0.05 : -0.12, leather = smoothstep(at - 0.03, at + 0.03, palm);
        c = lerp(float3(0.105, 0.128, 0.080) * (0.86 + 0.16 * grain + 0.12 * blotch), float3(0.27, 0.262, 0.235) * (0.82 + 0.30 * blotch), leather);
        shine = 0.10 * leather;
        float seam = 1 - smoothstep(0.02, 0.07, abs(palm - at));
        c *= 1 - 0.55 * seam;
        if (part < 1) { // three stitched ribs down the back of the hand
            float rib = 1; for (int s = -1; s <= 1; s++) rib = min(rib, abs(q.x - s * (0.011 + 0.045 * q.z)));
            float on = (1 - leather) * smoothstep(0.022, 0.030, q.z) * (1 - smoothstep(0.070, 0.078, q.z));
            c *= 1 + on * (0.30 * (1 - smoothstep(0.0008, 0.0016, rib)) - 0.30 * smoothstep(0.0010, 0.0018, rib) * (1 - smoothstep(0.0022, 0.0034, rib)));
        }
        if (part >= 1) { // cloth gathers over the finger joints
            float len = length(caps[v.id * 2 + 1].xyz - caps[v.id * 2].xyz), end = min(abs(v.along), abs(len - v.along));
            relief = sin(v.along * 1700) * (1 - smoothstep(0.004, 0.010, end)) * (1 - 0.6 * leather);
            c *= 1 - 0.16 * saturate(-relief);
        }
    } else if (part < 7) { // strap at the wrist
        c = float3(0.045, 0.052, 0.035) * (0.8 + 0.4 * grain);
    } else {               // flight suit sleeve, fading out up the arm
        float up = dot(hp, arm.xyz);
        c = float3(0.078, 0.092, 0.056) * (0.80 + 0.14 * grain + 0.30 * blotch);
        c *= 1 - 0.45 * (1 - smoothstep(0.0006, 0.0016, abs(up - 0.047)));  // hem
        a *= 1 - smoothstep(0.085, arm.w, up);
    }
    n = normalize(n + 0.22 * (float3(grain, blotch, noise(q * 260 + 7)) - 0.5) + 0.18 * relief * fwd.xyz);
    float lit = 0.28 + 0.72 * saturate(dot(n, light.xyz) * 0.6 + 0.4);
    float edge = lerp(0.50, 1, smoothstep(0.0, 0.45, saturate(dot(n, e)))), shade = 1 / (1 + 0.9 * fold);
    float gloss = shine * pow(saturate(dot(n, normalize(light.xyz + e))), 18);
    return float4((c * 1.5 * lit * edge * shade + gloss * shade) * a, a);
})";

struct HandView {
    static constexpr int MAXCAPS = 72;
    int TILE = 768;
    struct Cap { XrVector3f a; float ra; XrVector3f b; float rb; };
    struct Consts { XrVector4f ax, ay, af, eye, light, col, org, side, fwd, arm; Cap caps[MAXCAPS]; XrVector4f info[MAXCAPS]; }; // info: palm side of the piece, part
    Chain chain;
    ComPtr<ID3D11DeviceContext> dc;
    ComPtr<ID3D11RenderTargetView> rtv; ComPtr<ID3D11DepthStencilView> dsv;
    ComPtr<ID3D11Texture2D> color;
    ComPtr<ID3D11VertexShader> vs; ComPtr<ID3D11PixelShader> ps;
    ComPtr<ID3D11Buffer> cb; ComPtr<ID3D11RasterizerState> rs;
    DXGI_FORMAT fmt{};
    bool ready = false;
    XrCompositionLayerQuad last[4]; int lastCount = 0; bool lastDrawn[2]{};

    bool create(XrSession s, ID3D11Device* dev, int64_t f, int tile, int rows) {
        TILE = tile;
        fmt = (DXGI_FORMAT)f;
        ComPtr<ID3DBlob> v, p, err;
        auto compile = [&](const char* fn, const char* target, ComPtr<ID3DBlob>& out) {
            if (SUCCEEDED(D3DCompile(kHandShader, sizeof kHandShader - 1, "hand", nullptr, nullptr, fn, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err))) return true;
            Log("hand shader %s: %s", fn, err ? (const char*)err->GetBufferPointer() : "failed");
            return false;
        };
        if (!compile("vs", "vs_5_0", v) || !compile("ps", "ps_5_0", p)) return false;
        D3D11_TEXTURE2D_DESC td{(UINT)TILE * 2, (UINT)(TILE * rows), 1, 1, fmt, {4, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
        D3D11_TEXTURE2D_DESC zd = td; zd.Format = DXGI_FORMAT_D32_FLOAT; zd.BindFlags = D3D11_BIND_DEPTH_STENCIL;
        ComPtr<ID3D11Texture2D> z;
        CD3D11_BUFFER_DESC bd(sizeof(Consts), D3D11_BIND_CONSTANT_BUFFER);
        CD3D11_RASTERIZER_DESC rd(D3D11_DEFAULT); rd.CullMode = D3D11_CULL_NONE; rd.MultisampleEnable = TRUE;
        return SUCCEEDED(dev->CreateVertexShader(v->GetBufferPointer(), v->GetBufferSize(), nullptr, &vs))
            && SUCCEEDED(dev->CreatePixelShader(p->GetBufferPointer(), p->GetBufferSize(), nullptr, &ps))
            && SUCCEEDED(dev->CreateTexture2D(&td, nullptr, &color)) && SUCCEEDED(dev->CreateRenderTargetView(color.Get(), nullptr, &rtv))
            && SUCCEEDED(dev->CreateTexture2D(&zd, nullptr, &z)) && SUCCEEDED(dev->CreateDepthStencilView(z.Get(), nullptr, &dsv))
            && SUCCEEDED(dev->CreateBuffer(&bd, nullptr, &cb)) && SUCCEEDED(dev->CreateRasterizerState(&rd, &rs))
            && SUCCEEDED(dev->CreateDeferredContext(0, &dc)) && chain.create(s, f, TILE * 2, TILE * rows);
    }

    // Rounded cones along the bones, with extra ones between them so the palm is solid, in a flight glove and the end of
    // a sleeve. Parts: 0 palm, 1 to 5 thumb to little finger, 6 wrist strap, 7 sleeve.
    static int build(const XrHandJointLocationEXT* j, int h, const XrPosef& head, Consts& c) {
        int n = 0;
        auto P = [&](int i) { return j[i].pose.position; };
        const float cloth = 0.001f;
        auto rad = [&](int i, float d, float hi) { float r = j[i].radius; return (r > 0.002f ? std::clamp(r, 0.004f, hi) : d) + cloth; };
        XrVector3f pad{}; float part = 0;
        auto add = [&](XrVector3f a, float ra, XrVector3f b, float rb) { if (n < MAXCAPS) { c.info[n] = {pad.x, pad.y, pad.z, part}; c.caps[n++] = {a, ra, b, rb}; } };
        auto tip = [&](int d, int t, float rd, float rt) { // the joint is the end of the finger, so the last ball sits behind it
            XrVector3f v = P(d) - P(t);
            add(P(d), rd, P(t) + unit(v) * std::min(rt, length(v) * 0.7f), rt);
        };
        // carries the palm side along as the finger bends
        auto bend = [&](XrVector3f& from, XrVector3f to) {
            XrVector3f ax = cross(from, to); float co = dot(from, to);
            if (co > -0.95f) pad = unit(pad * co + cross(ax, pad) + ax * (dot(ax, pad) / (1 + co)));
            from = to;
        };
        XrVector3f fwd = unit(P(11) - P(1)), across = P(21) - P(6); across = unit(across - fwd * dot(across, fwd));
        const XrVector3f palm = cross(across, fwd) * (h ? -1.f : 1.f);
        const float mr = 0.012f + cloth;
        part = 1; pad = unit(palm * 0.5f + across * 0.85f);
        XrVector3f dir = unit(P(3) - P(2)); pad = unit(pad - dir * dot(pad, dir));
        add(P(2), rad(2, 0.013f, 0.016f), P(3), rad(3, 0.011f, 0.014f)); bend(dir, unit(P(4) - P(3)));
        add(P(3), rad(3, 0.011f, 0.014f), P(4), rad(4, 0.010f, 0.012f)); bend(dir, unit(P(5) - P(4)));
        tip(4, 5, rad(4, 0.010f, 0.012f), rad(5, 0.008f, 0.010f));
        for (int m = 6; m <= 21; m += 5) {
            float r1 = rad(m + 1, 0.010f, 0.012f), r2 = rad(m + 2, 0.0085f, 0.011f), r3 = rad(m + 3, 0.0075f, 0.010f);
            part = (float)(m / 5 + 1); pad = palm; dir = fwd;
            bend(dir, unit(P(m + 2) - P(m + 1))); add(P(m + 1), r1, P(m + 2), r2);
            bend(dir, unit(P(m + 3) - P(m + 2))); add(P(m + 2), r2, P(m + 3), r3);
            bend(dir, unit(P(m + 4) - P(m + 3))); tip(m + 3, m + 4, r3, rad(m + 4, 0.007f, 0.009f));
        }
        part = 0; pad = palm;
        XrVector3f side = unit(P(21) - P(6)) * 0.014f, wa = P(1) - side, wb = P(1) + side;
        for (int i = 0; i <= 9; i++) {                 // index to little finger across the palm
            int m = 6 + std::min(i / 3, 2) * 5; float t = (i - std::min(i / 3, 2) * 3) / 3.f;
            XrVector3f base = mix(P(m), P(m + 5), t), knuckle = mix(P(m + 1), P(m + 6), t);
            float rk = rad(m + 1, 0.010f, 0.012f) * (1 - t) + rad(m + 6, 0.010f, 0.012f) * t;
            add(base, mr, knuckle, rk);
            add(mix(wa, wb, i / 9.f), 0.014f, base, mr);
        }
        add(wa, 0.014f, P(2), rad(2, 0.013f, 0.016f));
        for (int i = 0; i < 12; i++) { float t = i * 0.06f; add(mix(P(2), P(3), t), 0.011f, mix(P(6), P(7), t), 0.011f); } // web of the thumb

        // The headset does not tell where the elbow is: it is worked out from the head and the wrist.
        XrVector3f look = rotate(head.orientation, {0, 0, -1}), right = rotate(head.orientation, {1, 0, 0});
        look = unit(XrVector3f{look.x, 0, look.z}); right = unit(XrVector3f{right.x, 0, right.z}) * (h ? 1.f : -1.f);
        XrVector3f shoulder = head.position + right * 0.18f + XrVector3f{0, -0.24f, 0} - look * 0.06f, reach = P(1) - shoulder;
        float l = std::clamp(length(reach), 0.10f, 0.56f), along = (l * l + 0.30f * 0.30f - 0.27f * 0.27f) / (2 * l);
        XrVector3f line = unit(reach), out = right * 0.4f + XrVector3f{0, -1, 0}; out = unit(out - line * dot(out, line));
        XrVector3f elbow = shoulder + line * along + out * sqrtf(std::max(0.f, 0.30f * 0.30f - along * along));
        XrVector3f back = fwd * -1.f, arm = unit(elbow - P(1));
        arm = dot(arm, back) > 0 ? unit(mix(back, arm, 0.6f)) : back;
        XrVector3f wide = across - arm * dot(across, arm); wide = unit(wide);
        pad = palm;
        auto ring = [&](float from, float to, float ra, float rb, float half) { for (float k : {-1.f, 0.f, 1.f}) add(P(1) + arm * from + wide * (k * half), ra, P(1) + arm * to + wide * (k * half), rb); };
        part = 0; ring(0, 0.045f, 0.0145f, 0.019f, 0.013f);
        part = 6; ring(0.014f, 0.022f, 0.0180f, 0.0190f, 0.013f);
        part = 7; ring(0.066f, 0.115f, 0.0250f, 0.0300f, 0.012f);
        c.org = {P(1).x, P(1).y, P(1).z, (float)n}; c.side = {across.x, across.y, across.z, 0};
        c.fwd = {fwd.x, fwd.y, fwd.z, 0}; c.arm = {arm.x, arm.y, arm.z, 0.135f};
        return n;
    }

    void setup() {
        const float clear[4]{};
        dc->ClearRenderTargetView(rtv.Get(), clear);
        dc->ClearDepthStencilView(dsv.Get(), D3D11_CLEAR_DEPTH, 1, 0);
        dc->OMSetRenderTargets(1, rtv.GetAddressOf(), dsv.Get());
        dc->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        dc->RSSetState(rs.Get());
        dc->VSSetShader(vs.Get(), nullptr, 0); dc->PSSetShader(ps.Get(), nullptr, 0);
        dc->VSSetConstantBuffers(0, 1, cb.GetAddressOf()); dc->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
    }
    bool finish(ID3D11DeviceContext* ctx) {
        dc->ResolveSubresource(chain.img[chain.index].texture, 0, color.Get(), 0, fmt);
        ComPtr<ID3D11CommandList> cl;
        bool ok = SUCCEEDED(dc->FinishCommandList(FALSE, &cl));
        if (ok) ctx->ExecuteCommandList(cl.Get(), TRUE); // TRUE: DCS's own state is put back
        chain.end();
        return ok;
    }

    struct Mark { XrVector3f at; int look; float r = 0; }; // r: another size than the look's own
    enum { PUSH, FLIP, OFF, HOT, READY, DOWN, BUBBLE, HELD }; // the last two in normal use, the others in the alignment test
    // Small balls at fixed points. Each eye's picture is taken from where DCS renders that eye but shown from
    // where the eye really is, so a ball covers the same pixels as the cockpit part behind it at any IPD setting.
    int marks(ID3D11DeviceContext* ctx, XrSpace local, const XrPosef& head, float dcsIpd, float realIpd, const std::vector<Mark>& at, XrCompositionLayerQuad* out) {
        if (!ready) return 0;
        if (!chain.begin()) { std::copy(last, last + lastCount, out); return lastCount; }
        setup();
        XrVector3f x = rotate(head.orientation, {1, 0, 0}), y = rotate(head.orientation, {0, 1, 0}), f = rotate(head.orientation, {0, 0, -1});
        float t = 0.6f;                                // tangent of the half field: 62 degrees across
        if (at.size() <= 2) for (auto& m : at) {       // wide enough for a control seen from the corner of the eye
            XrVector3f v = m.at - head.position; float z = dot(v, f);
            if (z > 0.1f) t = std::clamp((std::max(fabsf(dot(v, x)), fabsf(dot(v, y))) + 0.05f) / z, t, 1.3f);
        }
        for (int e = 0; e < 2; e++) {
            float side = e ? 0.5f : -0.5f;
            XrVector3f from = head.position + x * (side * dcsIpd), shown = head.position + x * (side * realIpd), l = unit(y * 0.8f - f * 0.6f);
            D3D11_VIEWPORT vp{(float)(e * TILE), 0, (float)TILE, (float)TILE, 0, 1};
            dc->RSSetViewports(1, &vp);
            Consts c{};
            c.ax = {x.x, x.y, x.z, 1 / t}; c.ay = {y.x, y.y, y.z, 1 / t}; c.af = {f.x, f.y, f.z, 0};
            c.eye = {from.x, from.y, from.z, 0}; c.light = {l.x, l.y, l.z, 0};
            static const struct { float r; XrVector4f col; } looks[] = {
                {0.0022f, {0.05f, 0.75f, 1.0f, 0.9f}}, {0.0022f, {0.45f, 0.45f, 1.0f, 0.9f}}, {0.0018f, {0.35f, 0.35f, 0.35f, 0.8f}},
                {0.0045f, {1.0f, 0.45f, 0.0f, 1.0f}}, {0.0050f, {1.0f, 0.95f, 0.45f, 1.0f}}, {0.0055f, {0.10f, 0.95f, 0.20f, 1.0f}},
                {0.0100f, {0.02f, 0.22f, 1.0f, 0.30f}}, {0.0100f, {0.05f, 0.35f, 1.0f, 0.55f}}};
            for (int look = 0; look < 8; look++) {
                int n = 0; c.light.w = look >= BUBBLE ? 1.f : 0.f;
                auto flush = [&] {
                    if (!n) return;
                    c.col = looks[look].col;
                    dc->UpdateSubresource(cb.Get(), 0, nullptr, &c, 0, 0);
                    dc->DrawInstanced(9 * 16 * 6, n, 0, 0);
                    n = 0;
                };
                for (auto& m : at) if (m.look == look) { float r = m.r > 0 ? m.r : looks[look].r; c.caps[n++] = {m.at, r, m.at, r}; if (n == MAXCAPS) flush(); }
                flush();
            }
            XrCompositionLayerQuad& q = out[e] = {XR_TYPE_COMPOSITION_LAYER_QUAD};
            q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
            q.space = local;
            q.eyeVisibility = e ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT;
            q.subImage.swapchain = chain.sc;
            q.subImage.imageRect = {{e * TILE, 0}, {TILE, TILE}};
            q.pose = {head.orientation, shown + f};    // one metre out
            q.size = {2 * t, 2 * t};
            last[e] = q;
        }
        return lastCount = finish(ctx) ? 2 : 0;
    }

    // joints[h] is null when that hand is not to be drawn. Fills quads; drawn[h] says which hands they show.
    int draw(ID3D11DeviceContext* ctx, XrSpace local, const XrPosef& head, float ipd, const XrHandJointLocationEXT* const joints[2],
             XrCompositionLayerQuad* out, bool drawn[2]) {
        drawn[0] = drawn[1] = false;
        if (!ready || (!joints[0] && !joints[1])) { lastCount = 0; return 0; }
        if (!chain.begin()) {                          // runtime busy: repeat the last picture where it was
            drawn[0] = lastDrawn[0]; drawn[1] = lastDrawn[1];
            std::copy(last, last + lastCount, out);
            return lastCount;
        }
        setup();
        XrVector3f up = rotate(head.orientation, {0, 1, 0});
        int n = 0;
        for (int h = 0; h < 2; h++) {
            if (!joints[h]) continue;
            Consts c{};
            int caps = build(joints[h], h, head, c);
            XrVector3f lo = c.caps[0].a, hi = lo;
            for (int i = 0; i < caps; i++) for (XrVector3f p : {c.caps[i].a, c.caps[i].b}) {
                lo = {std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z)};
                hi = {std::max(hi.x, p.x), std::max(hi.y, p.y), std::max(hi.z, p.z)};
            }
            XrVector3f mid = mix(lo, hi, 0.5f);
            XrCompositionLayerQuad q[2]; Consts k[2]; bool ok = true;
            for (int e = 0; e < 2 && ok; e++) {
                XrVector3f eye = head.position + rotate(head.orientation, {(e ? 0.5f : -0.5f) * ipd, 0, 0});
                XrVector3f f = unit(mid - eye), x = unit(cross(f, up)), y = cross(x, f);
                float d = length(mid - eye), half = 0.01f;
                for (int i = 0; i < caps && ok; i++) for (int b = 0; b < 2; b++) {
                    XrVector3f v = (b ? c.caps[i].b : c.caps[i].a) - eye; float r = b ? c.caps[i].rb : c.caps[i].ra;
                    float z = dot(v, f) - r;
                    if (z < 0.05f) { ok = false; break; } // at the face
                    half = std::max(half, (std::max(fabsf(dot(v, x)), fabsf(dot(v, y))) + r) * d / z);
                }
                half *= 1.03f;                         // empty border, so neighbouring pictures never bleed in
                XrVector3f l = unit(up * 0.8f - f * 0.6f);
                k[e] = c;
                k[e].ax = {x.x, x.y, x.z, d / half}; k[e].ay = {y.x, y.y, y.z, d / half}; k[e].af = {f.x, f.y, f.z, 0};
                k[e].eye = {eye.x, eye.y, eye.z, 0}; k[e].light = {l.x, l.y, l.z, 0};
                k[e].col = {0.50f, 0.56f, 0.62f, g_cfg.handOpacity};
                q[e] = {XR_TYPE_COMPOSITION_LAYER_QUAD};
                q[e].layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
                q[e].space = local;
                q[e].eyeVisibility = e ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT;
                q[e].subImage.swapchain = chain.sc;
                q[e].subImage.imageRect = {{e * TILE, h * TILE}, {TILE, TILE}};
                q[e].pose = {fromAxes(x, y, f * -1.f), mid};
                q[e].size = {half * 2, half * 2};
            }
            if (!ok) continue;
            for (int e = 0; e < 2; e++) {
                D3D11_VIEWPORT vp{(float)(e * TILE), (float)(h * TILE), (float)TILE, (float)TILE, 0, 1};
                dc->RSSetViewports(1, &vp);
                dc->UpdateSubresource(cb.Get(), 0, nullptr, &k[e], 0, 0);
                dc->DrawInstanced(9 * 16 * 6, caps, 0, 0);
                last[n] = out[n] = q[e]; n++;
            }
            drawn[h] = true;
        }
        if (!finish(ctx)) { n = 0; drawn[0] = drawn[1] = false; }
        lastCount = n; lastDrawn[0] = drawn[0]; lastDrawn[1] = drawn[1];
        return n;
    }
};

struct Finger {
    bool ready = false, had = false;
    int key = -1;
    float x = 0, y = 0, z = 0;            // last tip: panel pixels, metres in front
    bool pinched = false; Clock::time_point pinchAt{};
};
struct Cdu {
    bool enabled = false, open = false, keyWasDown = false;
    Chain panel;
    XrPosef anchor{{0, 0, 0, 1}, {0, 0, 0}};
    XrHandTrackerEXT hand[2]{};
    Finger f[2];
    Clock::time_point openedAt{};
    std::vector<uint8_t> pending;
    bool drawn = false;                   // an image of this opening has been uploaded
    uint32_t pressId = 0;
    // moving the panel
    int grab = -1;                        // hand holding the title bar
    bool pinching[2]{true, true}, barNear = false;
    XrVector3f grabAt{}, pinch{};         // where it is held (panel space), smoothed pinch point
    Clock::time_point grabSeen{};
};
// Cockpit model space to LOCAL, learned by comparing the camera DCS reports with the tracked head.
struct Align {
    std::vector<XrPosef> ring;            // recent readings of where the cockpit is
    XrPosef at{};
    bool sure() const { return have && !doubt && off < 3; } // no new presses at the first signs of a moved view
    bool have = false, doubt = false; int off = 0;          // doubt: DCS recentred, new place not learned yet
    int tilted = 0, seen = 0;
    uint32_t seq = 0; XrPosef head{{0, 0, 0, 1}, {0, 0, 0}};
    bool appKnown = false; XrPosef app{};  // the space DCS draws in
    Clock::time_point logged{}, doubtAt{};
};
struct TouchHand {
    int hot = -1; Clock::time_point hotAt{};
    XrVector3f tip{}; float depth = 0; bool had = false;
    // push: pause on a button, then jab forwards; or simply go through where the panel looks to be
    XrVector3f stillTip{}, settleTip{}; Clock::time_point stillAt{}, settleAt{}; int settled = -1; float settleDepth = 0;
    bool front = false;
    int press = -1; float peak = 0;
    // pinch: the switch under the open hand is taken and follows the hand
    bool pinched = true, seen = false; int lastSwitch = -1; Clock::time_point lastSwitchAt{};
    int grab = -1, step = 0; XrVector3f from{};
    // twist: the hand's roll about the knob's axis, smoothed; turn is what the knob is given
    XrQuaternionf roll{0, 0, 0, 1}; bool rolling = false, pull = false; Clock::time_point turnAt{};
    float raw = 0, smooth = 0, turn = 0, rate = 0;
    uint32_t id = 0;
    bool shown = false; Clock::time_point since{};         // drawn; since when it has been about to change
};
static uint32_t g_touchId = GetTickCount();            // never reused, also when DCS rebuilds the VR session: Lua ignores old ids
struct Touch {
    HandView marks; Chain label;
    Align align; int plane = NO_PLANE;                     // whose cockpit align is about
    TouchHand hand[2];
    Clock::time_point diagAt[2]{}; int diags = 0, misses = 0;
    bool shown = true, keyWasDown = false;
    XrVector3f rest[2]{}; Clock::time_point restAt[2]{}; bool noted[2]{};
    std::wstring text; std::vector<uint8_t> pending;
};
struct Session {
    Cdu cdu;
    Touch touch;
    HandView hands;
    XrSession handle = XR_NULL_HANDLE;
    ComPtr<ID3D11DeviceContext> ctx;
    XrSpace local = XR_NULL_HANDLE, view = XR_NULL_HANDLE;
    Chain panel, cursor;
    Worker worker;
    bool ready = false;
    // gaze state, render thread only
    bool shown = false, armed = true, mouseDown = false;
    XrPosef anchor{{0, 0, 0, 1}, {0, 0, 0}};
    uint32_t rev = 0;
    int hot = 0;
    float armX = 0, armY = 0;
    std::vector<uint8_t> pending; uint32_t pendingRev = 0, uploadedRev = 0;
};
static std::mutex g_mx;
static Session* g_s;

// ---- probe (log only): is hand tracking delivered, how steady is it, and where is
// the head and mouse when the user clicks a cockpit button -----------------------
struct Probe {
    XrHandTrackerEXT hand[2]{};
    int frames = 0, active[2]{}, tracked[2]{};
    float moved[2]{};
    XrVector3f last[2]{};
    bool had[2]{}, down = false;
    Clock::time_point next{};

    void start(XrInstance inst, XrSystemId sys, XrSession s) {
        *this = Probe{};
        XrSystemHandTrackingPropertiesEXT hp{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
        XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &hp};
        XrResult r = nextGetSystemProperties ? nextGetSystemProperties(inst, sys, &sp) : XR_ERROR_FUNCTION_UNSUPPORTED;
        Log("PROBE hand tracking: extension %s, system supports it: %s (%d)", nextCreateHandTracker ? "enabled" : "not enabled",
            hp.supportsHandTracking ? "yes" : "no", r);
        if (!nextCreateHandTracker || !nextLocateHandJoints || !nextDestroyHandTracker) return;
        for (int h = 0; h < 2; h++) {
            XrHandTrackerCreateInfoEXT ci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
            ci.hand = h ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
            ci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
            r = nextCreateHandTracker(s, &ci, &hand[h]);
            if (XR_FAILED(r)) hand[h] = XR_NULL_HANDLE;
            Log("PROBE %s hand tracker: %d", h ? "right" : "left", r);
        }
    }
    void frame(XrTime time, XrSpace local, XrSpace view) {
        frames++;
        for (int h = 0; h < 2; h++) {
            if (hand[h] == XR_NULL_HANDLE) continue;
            XrHandJointLocationEXT j[XR_HAND_JOINT_COUNT_EXT]{};
            XrHandJointLocationsEXT out{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
            out.jointCount = XR_HAND_JOINT_COUNT_EXT; out.jointLocations = j;
            XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, local, time};
            if (XR_FAILED(nextLocateHandJoints(hand[h], &li, &out)) || !out.isActive) { had[h] = false; continue; }
            active[h]++;
            const auto& tip = j[XR_HAND_JOINT_INDEX_TIP_EXT];
            if (!(tip.locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT)) { had[h] = false; continue; }
            if (tip.locationFlags & XR_SPACE_LOCATION_POSITION_TRACKED_BIT) tracked[h]++;
            if (had[h]) { XrVector3f d = tip.pose.position - last[h]; moved[h] += sqrtf(d.x * d.x + d.y * d.y + d.z * d.z); }
            last[h] = tip.pose.position; had[h] = true;
        }
        bool d = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (d && !down) {
            XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
            POINT c{}; RECT w{};
            GetCursorPos(&c);
            if (HWND fg = GetForegroundWindow()) GetWindowRect(fg, &w);
            if (XR_SUCCEEDED(nextLocateSpace(view, local, time, &l)))
                Log("PROBE click mouse=%ld,%ld window=%ld,%ld,%ld,%ld head pos=%.4f,%.4f,%.4f rot=%.5f,%.5f,%.5f,%.5f", c.x, c.y, w.left, w.top, w.right, w.bottom,
                    l.pose.position.x, l.pose.position.y, l.pose.position.z, l.pose.orientation.x, l.pose.orientation.y, l.pose.orientation.z, l.pose.orientation.w);
        }
        down = d;
        auto now = Clock::now();
        if (now < next) return;
        next = now + std::chrono::seconds(1);
        for (int h = 0; h < 2; h++) if (active[h])
            Log("PROBE %s hand: active %d/%d frames, tip tracked %d, moved %.1f mm, tip at %.3f,%.3f,%.3f", h ? "right" : "left", active[h], frames,
                tracked[h], moved[h] * 1000, last[h].x, last[h].y, last[h].z);
        frames = 0;
        for (int h = 0; h < 2; h++) { active[h] = tracked[h] = 0; moved[h] = 0; }
    }
    void stop() {
        for (auto& h : hand) if (h != XR_NULL_HANDLE) { nextDestroyHandTracker(h); h = XR_NULL_HANDLE; }
    }
};
static Probe g_probe;

static void destroySession() {
    Session* s = g_s;
    if (!s) return;
    g_s = nullptr;
    s->worker.join();
    g_probe.stop();
    for (auto h : s->cdu.hand) if (h != XR_NULL_HANDLE) nextDestroyHandTracker(h);
    s->cdu.panel.destroy(); s->hands.chain.destroy(); s->touch.marks.chain.destroy(); s->touch.label.destroy();
    s->panel.destroy(); s->cursor.destroy();
    if (s->local != XR_NULL_HANDLE) nextDestroySpace(s->local);
    if (s->view != XR_NULL_HANDLE) nextDestroySpace(s->view);
    delete s;
}

static void startCdu(Session& s, XrInstance inst, XrSystemId sys, int64_t fmt) {
    XrSystemHandTrackingPropertiesEXT hp{XR_TYPE_SYSTEM_HAND_TRACKING_PROPERTIES_EXT};
    XrSystemProperties sp{XR_TYPE_SYSTEM_PROPERTIES, &hp};
    if (nextGetSystemProperties) nextGetSystemProperties(inst, sys, &sp);
    if (!hp.supportsHandTracking || !nextCreateHandTracker || !nextLocateHandJoints || !nextDestroyHandTracker) {
        Log("CDU off: the headset does not report hand tracking (check the Quest and Virtual Desktop settings, then restart DCS)");
        return;
    }
    for (int h = 0; h < 2; h++) {
        XrHandTrackerCreateInfoEXT ci{XR_TYPE_HAND_TRACKER_CREATE_INFO_EXT};
        ci.hand = h ? XR_HAND_RIGHT_EXT : XR_HAND_LEFT_EXT;
        ci.handJointSet = XR_HAND_JOINT_SET_DEFAULT_EXT;
        if (XR_FAILED(nextCreateHandTracker(s.handle, &ci, &s.cdu.hand[h]))) s.cdu.hand[h] = XR_NULL_HANDLE;
    }
    s.cdu.enabled = s.cdu.panel.create(s.handle, fmt, CDU_W, CDU_H);
    Log("CDU %s", s.cdu.enabled ? "ready" : "off: could not create its image");
    if (s.cdu.enabled && g_cfg.hand) {
        ComPtr<ID3D11Device> dev; s.ctx->GetDevice(&dev);
        s.hands.ready = s.hands.create(s.handle, dev.Get(), fmt, 768, 2);
        Log("hand drawing %s", s.hands.ready ? "ready" : "unavailable, showing a fingertip dot instead");
    }
    if (s.cdu.enabled && (g_cfg.touch || g_cfg.touchTest)) {
        ComPtr<ID3D11Device> dev; s.ctx->GetDevice(&dev);
        s.touch.marks.ready = s.touch.marks.create(s.handle, dev.Get(), fmt, 1024, 1) && s.touch.label.create(s.handle, fmt, LABEL_W, LABEL_H);
        Log("TOUCH %s %s, %d controls in %d aircraft", g_cfg.touchTest ? "test" : "controls", s.touch.marks.ready ? "on" : "unavailable", kTouchCount, PLANE_COUNT - 1);
    }
}

#include "picture.inc"

static XrResult XRAPI_CALL my_xrCreateSession(XrInstance inst, const XrSessionCreateInfo* info, XrSession* out) {
    XrResult r = nextCreateSession(inst, info, out);
    if (XR_FAILED(r)) { Log("DCS could not start a VR session (%d)", r); return r; }
    const XrGraphicsBindingD3D11KHR* gb = nullptr;
    for (auto* p = (const XrBaseInStructure*)info->next; p; p = p->next)
        if (p->type == XR_TYPE_GRAPHICS_BINDING_D3D11_KHR) gb = (const XrGraphicsBindingD3D11KHR*)p;
    if (!gb || !gb->device) { Log("session is not D3D11; radial disabled"); return r; }

    std::lock_guard<std::mutex> l(g_mx);
    if (g_s) { Log("second session ignored"); return r; }
    loadConfig();
    auto* s = new Session;
    g_s = s;
    s->handle = *out;
    gb->device->GetImmediateContext(&s->ctx);

    uint32_t n = 0;
    nextEnumerateSwapchainFormats(*out, 0, &n, nullptr);
    std::vector<int64_t> f(n);
    if (n) nextEnumerateSwapchainFormats(*out, n, &n, f.data());
    int64_t fmt = 0;
    for (int64_t want : {(int64_t)DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, (int64_t)DXGI_FORMAT_R8G8B8A8_UNORM_SRGB,
                         (int64_t)DXGI_FORMAT_B8G8R8A8_UNORM, (int64_t)DXGI_FORMAT_R8G8B8A8_UNORM})
        if (!fmt && std::find(f.begin(), f.end(), want) != f.end()) fmt = want;
    bool swz = fmt == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || fmt == DXGI_FORMAT_R8G8B8A8_UNORM;

    XrReferenceSpaceCreateInfo rs{XR_TYPE_REFERENCE_SPACE_CREATE_INFO};
    rs.poseInReferenceSpace.orientation.w = 1;
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_LOCAL;
    bool ok = fmt && XR_SUCCEEDED(nextCreateReferenceSpace(*out, &rs, &s->local));
    rs.referenceSpaceType = XR_REFERENCE_SPACE_TYPE_VIEW;
    ok = ok && XR_SUCCEEDED(nextCreateReferenceSpace(*out, &rs, &s->view));
    ok = ok && s->panel.create(*out, fmt, W, H) && s->cursor.create(*out, fmt, CUR, CUR);
    if (!ok) { Log("session setup failed (format %lld); radial disabled", (long long)fmt); destroySession(); return r; }
    s->ready = true;
    if (g_cfg.cdu) startCdu(*s, inst, info->systemId, fmt);
    s->worker.rgba = swz;
    s->worker.start();
    Log("session ready, format %lld", (long long)fmt);
    hudReport(gb->device);    if (g_cfg.slim) slimStart(gb->device, g_cfg.slim);
    if (g_cfg.perf) perfStart(gb->device);
    if (g_cfg.probe) g_probe.start(inst, info->systemId, *out);
    return r;
}

static XrResult XRAPI_CALL my_xrDestroySession(XrSession h) {
    { std::lock_guard<std::mutex> l(g_mx); if (g_s && g_s->handle == h) { slimReport(); perfStop(); picStop(); destroySession(); } }
    return nextDestroySession(h);
}

// Gaze hit on the panel in panel pixels relative to the centre, y up.
static bool gazeHit(const Session& s, const XrPosef& head, float& x, float& y) {
    XrQuaternionf inv = conj(s.anchor.orientation);
    XrVector3f o = rotate(inv, head.position - s.anchor.position);
    XrVector3f d = rotate(inv, rotate(head.orientation, {0, 0, -1}));
    if (o.z <= 0.05f || d.z > -0.05f) return false; // behind the panel or looking away
    float t = -o.z / d.z, k = W / g_cfg.width;
    x = (o.x + d.x * t) * k; y = (o.y + d.y * t) * k;
    return true;
}
static int pickSlot(const Menu& m, int cur, float x, float y) {
    float r = hypotf(x, y);
    if (r < (cur ? R_IN * 0.8f : R_IN) || r > R_OUT * 3) return 0;
    float deg = atan2f(x, y) * 180 / PI;
    if (deg < 0) deg += 360;
    if (cur && m.items[cur].used) { // hysteresis: hold the slice a little past its edge
        float d = fabsf(deg - cur * 30.f); d = std::min(d, 360 - d);
        if (d < 18) return cur;
    }
    int k = (int)lroundf(deg / 30) % 12;
    if (k == 0) k = 12;
    return m.items[k].used ? k : 0;
}

static XrQuaternionf mul(XrQuaternionf a, XrQuaternionf b) {
    return {a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y, a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
            a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w, a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}
static XrPosef compose(const XrPosef& a, const XrPosef& b) { return {mul(a.orientation, b.orientation), a.position + rotate(a.orientation, b.position)}; }
static XrPosef inverse(const XrPosef& a) { XrQuaternionf q = conj(a.orientation); return {q, rotate(q, a.position * -1.f)}; }

static XrQuaternionf uprightAlong(XrVector3f f, float pitchOffset, float lo, float hi) {
    float yaw = atan2f(-f.x, -f.z), pitch = std::clamp(asinf(std::clamp(f.y, -1.f, 1.f)) + pitchOffset, lo, hi);
    float cy = cosf(yaw / 2), sy = sinf(yaw / 2), cp = cosf(pitch / 2), sp = sinf(pitch / 2);
    return {cy * sp, sy * cp, -sy * sp, cy * cp}; // yaw * pitch, no roll
}
static XrPosef poseAhead(const XrPosef& head, float distance, float pitchOffset, float lo, float hi) {
    XrPosef p;
    p.orientation = uprightAlong(rotate(head.orientation, {0, 0, -1}), pitchOffset, lo, hi);
    p.position = head.position + rotate(p.orientation, {0, 0, -distance});
    return p;
}

static XrCompositionLayerQuad quad(const Session& s, const Chain& c, XrPosef pose, float w, float h) {
    XrCompositionLayerQuad q{XR_TYPE_COMPOSITION_LAYER_QUAD};
    q.layerFlags = XR_COMPOSITION_LAYER_BLEND_TEXTURE_SOURCE_ALPHA_BIT;
    q.space = s.local;
    q.eyeVisibility = XR_EYE_VISIBILITY_BOTH;
    q.subImage.swapchain = c.sc;
    q.subImage.imageRect = {{0, 0}, {c.w, c.h}};
    q.pose = pose;
    q.size = {w, h};
    return q;
}

// Fills up to two quads; returns how many to submit.
static int updateRadial(Session& s, XrTime time, XrCompositionLayerQuad* out) {
    Menu m;
    bool live;
    {
        std::lock_guard<std::mutex> l(s.worker.mx);
        live = s.worker.menu.open && Clock::now() - s.worker.lastRx < std::chrono::milliseconds(1500);
        if (live) m = s.worker.menu;
        if (s.worker.fresh) {
            s.pending.swap(s.worker.pixels); s.pendingRev = s.worker.pixelsRev; s.worker.fresh = false;
        }
        if (!s.cursor.valid && !s.worker.cursorPx.empty() && s.cursor.upload(s.ctx.Get(), s.worker.cursorPx))
            s.worker.cursorPx.clear();
    }
    if (!live) { s.shown = false; s.hot = 0; return 0; }

    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    bool tracked = XR_SUCCEEDED(nextLocateSpace(s.view, s.local, time, &loc)) && (loc.locationFlags & need) == need;
    if (!s.shown) {
        if (!tracked) return 0;
        s.anchor = poseAhead(loc.pose, g_cfg.distance, g_cfg.pitchOffset, -PI, PI);
        s.shown = true; s.armed = true; s.hot = 0; s.rev = m.rev;
        s.mouseDown = true; // ignore a button already held when the menu opens
    }
    float x = 0, y = 0;
    bool hit = tracked && gazeHit(s, loc.pose, x, y);
    if (m.rev != s.rev) {
        // New submenu under the same gaze: wait for a deliberate move before highlighting.
        s.rev = m.rev; s.hot = 0;
        s.armed = !hit || hypotf(x, y) < R_IN;
        s.armX = x; s.armY = y;
    }
    if (!s.armed && hit && (hypotf(x, y) < R_IN || hypotf(x - s.armX, y - s.armY) > 60)) s.armed = true;
    s.hot = hit && s.armed ? pickSlot(m, s.hot, x, y) : 0;

    int click = 0;
    if (g_cfg.mouseClick) {
        bool down = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
        if (down && !s.mouseDown) click = s.hot;
        s.mouseDown = down;
    }
    {
        std::lock_guard<std::mutex> l(s.worker.mx);
        if (s.worker.menu.rev == m.rev) {
            s.worker.hot = s.hot;
            if (click) { s.worker.click = click; s.worker.clickRev = m.rev; }
        }
    }
    if (!s.pending.empty() && s.panel.upload(s.ctx.Get(), s.pending)) { s.uploadedRev = s.pendingRev; s.pending.clear(); }
    if (!s.panel.valid || s.uploadedRev != m.rev) return 0; // never show a previous menu's image

    float ppm = W / g_cfg.width;
    out[0] = quad(s, s.panel, s.anchor, g_cfg.width, H / ppm);
    if (!hit || !s.cursor.valid) return 1;
    XrPosef p = s.anchor;
    p.position = p.position + rotate(p.orientation, {std::clamp(x, -MID_X, MID_X) / ppm, std::clamp(y, -MID_Y, MID_Y) / ppm, 0.005f});
    out[1] = quad(s, s.cursor, p, CUR / ppm, CUR / ppm);
    return 2;
}

// ---- CDU panel -----------------------------------------------------------------

static int keyAt(float x, float y) {
    for (int i = 0; i < kKeyCount; i++) {
        const CduKey& k = kKeys[i];
        if (x >= k.x - 6 && x <= k.x + k.w + 6 && y >= k.y - 6 && y <= k.y + k.h + 6) return i;
    }
    return -1;
}

// Palm towards the face, thumb and middle finger pinched for half a second, hand in view.
// (Thumb and index with the palm facing you is the Quest's own menu gesture.)
static bool toggleGesture(Finger& f, const XrHandJointLocationEXT* j, const XrPosef& head) {
    float gap = length(j[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position - j[XR_HAND_JOINT_MIDDLE_TIP_EXT].pose.position);
    const XrPosef& palm = j[XR_HAND_JOINT_PALM_EXT].pose;
    XrVector3f d = palm.position - head.position;
    float len = std::max(length(d), 0.01f);
    bool facing = dot(rotate(palm.orientation, {0, -1, 0}), d * (-1 / len)) > 0.5f;
    bool inView = dot(rotate(head.orientation, {0, 0, -1}), d * (1 / len)) > 0.80f;
    auto now = Clock::now();
    if (gap > 0.035f) { f.pinched = false; f.pinchAt = {}; return false; }
    if (gap > 0.022f || !facing || !inView) { if (!f.pinched) f.pinchAt = {}; return false; }
    if (f.pinched) return false;                      // must open the pinch before it counts again
    if (f.pinchAt == Clock::time_point{}) f.pinchAt = now;
    if (now - f.pinchAt < std::chrono::milliseconds(500)) return false;
    f.pinched = true;
    return true;
}

// Tracks one fingertip against the panel. Returns true while the tip should be shown.
static bool updateFinger(Cdu& c, Finger& f, const XrHandJointLocationEXT* j, bool tracked, bool armed, int& hover, int& pressedNow) {
    if (!tracked) { f.ready = f.had = false; f.key = -1; return false; }
    XrQuaternionf inv = conj(c.anchor.orientation);
    XrVector3f t = rotate(inv, j[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position - c.anchor.position);
    XrVector3f mid = rotate(inv, j[XR_HAND_JOINT_MIDDLE_TIP_EXT].pose.position - c.anchor.position);
    float ppm = CDU_W / g_cfg.cduWidth;
    float x = CDU_W / 2.f + t.x * ppm, y = CDU_H / 2.f - t.y * ppm, z = t.z;
    bool on = x >= 0 && x <= CDU_W && y >= 0 && y <= CDU_H;
    if (f.key >= 0) {
        if (z > 0.012f || z < -0.10f || x < -60 || x > CDU_W + 60 || y < -60 || y > CDU_H + 60) f.key = -1;
    } else if (!on || z < -0.06f) f.ready = false;    // came round the side or from behind
    else if (z > 0.008f) f.ready = armed;
    else if (z <= 0 && f.ready) {
        f.ready = false;
        // where the tip crossed the surface, not where the frame happened to catch it
        float a = f.had && f.z > z ? std::clamp(f.z / (f.z - z), 0.f, 1.f) : 1.f;
        bool pointing = mid.z - z > 0.010f;           // index leads, so not a flat palm
        if (pointing) f.key = pressedNow = keyAt(f.had ? f.x + (x - f.x) * a : x, f.had ? f.y + (y - f.y) * a : y);
    }
    if (f.key < 0 && f.ready && z < 0.07f) hover = keyAt(x, y);
    f.x = x; f.y = y; f.z = z; f.had = true;
    return on && z < 0.15f && z > -0.06f;
}

// The space DCS renders in, so a saved place stays put in the cockpit when DCS recentres it.
static XrPosef appPose(const Session& s, XrSpace app, XrTime time) {
    XrSpaceLocation l{XR_TYPE_SPACE_LOCATION};
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    if (app != XR_NULL_HANDLE && XR_SUCCEEDED(nextLocateSpace(app, s.local, time, &l)) && (l.locationFlags & need) == need) return l.pose;
    return {{0, 0, 0, 1}, {0, 0, 0}};
}

static void dropPanel(Session& s, XrSpace app, XrTime time) {
    s.cdu.grab = -1;
    XrPosef p = compose(inverse(appPose(s, app, time)), s.cdu.anchor);
    g_cfg.place = p; g_cfg.placed = true;
    char b[200];
    snprintf(b, sizeof b, "%.4f %.4f %.4f %.5f %.5f %.5f %.5f", p.position.x, p.position.y, p.position.z, p.orientation.x, p.orientation.y, p.orientation.z, p.orientation.w);
    std::lock_guard<std::mutex> l(s.worker.mx);
    s.worker.savePlace = b;
}

// Thumb and index finger pinched on the title bar carry the panel; it keeps facing the head.
static void updateGrab(Session& s, const XrHandJointLocationEXT j[2][XR_HAND_JOINT_COUNT_EXT], const bool ok[2], const XrPosef& head, XrSpace app, XrTime time) {
    Cdu& c = s.cdu;
    auto now = Clock::now();
    const float ppm = CDU_W / g_cfg.cduWidth;
    c.barNear = false;
    for (int h = 0; h < 2; h++) {
        if (!ok[h]) {                                  // tracking may blink for a moment without dropping the panel
            c.pinching[h] = true;
            if (c.grab == h && now - c.grabSeen > std::chrono::milliseconds(300)) dropPanel(s, app, time);
            continue;
        }
        XrVector3f a = j[h][XR_HAND_JOINT_THUMB_TIP_EXT].pose.position, b = j[h][XR_HAND_JOINT_INDEX_TIP_EXT].pose.position;
        float gap = length(a - b);
        XrVector3f at = mix(a, b, 0.5f);
        if (c.grab == h) {
            c.grabSeen = now;
            if (gap > 0.032f) { dropPanel(s, app, time); c.pinching[h] = false; continue; }
            c.pinch = mix(c.pinch, at, 0.4f);
            c.anchor.orientation = uprightAlong(unit(c.anchor.position - head.position), 0, -80 * PI / 180, 80 * PI / 180);
            c.anchor.position = c.pinch - rotate(c.anchor.orientation, c.grabAt);
            continue;
        }
        XrVector3f p = rotate(conj(c.anchor.orientation), at - c.anchor.position);
        float x = CDU_W / 2.f + p.x * ppm, y = CDU_H / 2.f - p.y * ppm;
        bool bar = x > 105 && x < 895 && y > -90 && y < 62 && fabsf(p.z) < 0.05f;
        c.barNear |= bar;
        bool pinched = gap < (c.pinching[h] ? 0.032f : 0.022f);
        if (bar && pinched && !c.pinching[h] && c.grab < 0 && c.f[h].key < 0) { c.grab = h; c.grabAt = p; c.pinch = at; c.grabSeen = now; }
        c.pinching[h] = pinched;
    }
}

// Head and both hands in LOCAL space. False without a head pose.
static bool locateBody(Session& s, XrTime time, XrSpaceLocation& loc, XrHandJointLocationEXT j[2][XR_HAND_JOINT_COUNT_EXT], bool ok[2]) {
    Cdu& c = s.cdu;
    const XrSpaceLocationFlags need = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    if (XR_FAILED(nextLocateSpace(s.view, s.local, time, &loc)) || (loc.locationFlags & need) != need) return false;
    for (int h = 0; h < 2; h++) {
        if (c.hand[h] == XR_NULL_HANDLE) continue;
        XrHandJointLocationsEXT o{XR_TYPE_HAND_JOINT_LOCATIONS_EXT};
        o.jointCount = XR_HAND_JOINT_COUNT_EXT; o.jointLocations = j[h];
        XrHandJointsLocateInfoEXT li{XR_TYPE_HAND_JOINTS_LOCATE_INFO_EXT, nullptr, s.local, time};
        ok[h] = XR_SUCCEEDED(nextLocateHandJoints(c.hand[h], &li, &o)) && o.isActive;
        for (int k : {XR_HAND_JOINT_INDEX_TIP_EXT, XR_HAND_JOINT_MIDDLE_TIP_EXT, XR_HAND_JOINT_THUMB_TIP_EXT, XR_HAND_JOINT_PALM_EXT})
            ok[h] = ok[h] && (j[h][k].locationFlags & need) == need;
    }
    return true;
}
static bool fullHand(const XrHandJointLocationEXT* j) {
    bool all = true;
    for (int i = 0; i < XR_HAND_JOINT_COUNT_EXT; i++) all = all && (j[i].locationFlags & XR_SPACE_LOCATION_POSITION_VALID_BIT);
    return all;
}

static int updateCdu(Session& s, XrTime time, float ipd, XrSpace app, XrCompositionLayerQuad* out) {
    Cdu& c = s.cdu;
    if (!c.enabled) return 0;
    auto now = Clock::now();
    bool live;
    {
        std::lock_guard<std::mutex> l(s.worker.mx);
        bool fresh_ = now - s.worker.cduRx < std::chrono::milliseconds(2500);
        live = s.worker.plane == A10 && fresh_;
        if (c.open && s.worker.plane > A10 && fresh_) { // those cockpits have no CDU
            c.open = false; c.grab = -1; for (auto& f : c.f) { f.key = -1; f.ready = f.had = false; f.pinchAt = {}; }
            s.worker.cduOpen = false; s.worker.cduHover = s.worker.cduPressed = -1; s.worker.cduBar = 0;
            Log("CDU panel closed: other aircraft");
        }
        if (s.worker.cduFresh) { c.pending.swap(s.worker.cduPixels); s.worker.cduFresh = false; }
    }
    if (!live && !c.open) return 0;                   // no cost outside the A-10C II

    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    XrHandJointLocationEXT j[2][XR_HAND_JOINT_COUNT_EXT]{};
    bool ok[2]{};
    if (!locateBody(s, time, loc, j, ok)) return 0;

    if (c.open) updateGrab(s, j, ok, loc.pose, app, time);
    bool toggle = false;
    if (g_cfg.cduGesture && c.grab < 0) for (int h = 0; h < 2; h++) {
        if (ok[h]) toggle |= toggleGesture(c.f[h], j[h], loc.pose);
        else c.f[h].pinchAt = {};
    }
    bool hk = hotkeyDown();
    toggle |= hk && !c.keyWasDown;
    c.keyWasDown = hk;

    int hover = -1, fresh = -1, held = -1;
    bool tip[2]{}, click = toggle;
    if (c.grab >= 0) {
        if (toggle) dropPanel(s, app, time);
        for (auto& f : c.f) { f.key = -1; f.ready = f.had = false; f.pinchAt = {}; }   // no presses while moving
    } else if (c.open && !toggle) {
        bool armed = now - c.openedAt > std::chrono::milliseconds(600);
        for (int h = 0; h < 2; h++) {
            int hit = -1;
            tip[h] = updateFinger(c, c.f[h], j[h], ok[h], armed, hover, hit);
            if (hit >= 0) fresh = hit;
        }
        for (auto& f : c.f) if (f.key >= 0) held = f.key;
        if (fresh >= 0) {
            held = fresh; click = true; c.pressId++;
            if (kKeys[fresh].cmd < 0) toggle = true;  // the panel's X
        }
    }
    if (toggle) {
        c.open = !c.open;
        for (auto& f : c.f) { f.key = -1; f.ready = f.had = false; }
        held = hover = -1; tip[0] = tip[1] = false;
        if (c.open) {
            c.anchor = poseAhead(loc.pose, g_cfg.cduDistance, 0, -50 * PI / 180, 10 * PI / 180);
            c.grab = -1; c.barNear = false; c.pinching[0] = c.pinching[1] = true;
            if (g_cfg.placed) {
                XrPosef p = compose(appPose(s, app, time), g_cfg.place);
                float d = length(p.position - loc.pose.position);
                if (d < 1.0f) c.anchor = p;
                else Log("saved CDU place is %.1f m away, opening in view instead", d);
            }
            c.openedAt = now; c.drawn = false; c.pending.clear();
        }
        Log("CDU panel %s", c.open ? "opened" : "closed");
    }
    {
        std::lock_guard<std::mutex> l(s.worker.mx);
        Worker& w = s.worker;
        w.cduOpen = c.open; w.cduHover = hover; w.cduPressed = held; w.cduPressId = c.pressId;
        w.cduBar = c.grab >= 0 ? 2 : c.barNear ? 1 : 0;
        w.wantClick |= click;
    }
    if (!c.open) return 0;
    if (!c.pending.empty() && c.panel.upload(s.ctx.Get(), c.pending)) { c.pending.clear(); c.drawn = true; }
    if (!c.drawn || !c.panel.valid) return 0;

    float ppm = CDU_W / g_cfg.cduWidth;
    int n = 0;
    out[n++] = quad(s, c.panel, c.anchor, g_cfg.cduWidth, CDU_H / ppm);
    const XrHandJointLocationEXT* show[2]{}; bool drawn[2];
    for (int h = 0; h < 2; h++) if (ok[h] && fullHand(j[h])) show[h] = j[h];
    n += s.hands.draw(s.ctx.Get(), s.local, loc.pose, ipd, show, out + n, drawn);
    for (int h = 0; h < 2; h++) if (tip[h] && !drawn[h] && s.cursor.valid) {
        XrPosef p = c.anchor;                          // the dot stops at the surface, like a real key would
        p.position = p.position + rotate(p.orientation, {(c.f[h].x - CDU_W / 2.f) / ppm, (CDU_H / 2.f - c.f[h].y) / ppm, std::max(c.f[h].z, 0.002f)});
        out[n++] = quad(s, s.cursor, p, 0.022f, 0.022f);
    }
    return n;
}

// ---- touch alignment test: markers on the cockpit's controls, presses nothing ----
static float yawOf(XrQuaternionf q) { XrVector3f f = rotate(q, {0, 0, -1}); return atan2f(-f.x, -f.z) * 180 / PI; }
static float angleBetween(XrQuaternionf a, XrQuaternionf b) {
    return 2 * acosf(std::min(1.f, fabsf(a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w))) * 180 / PI;
}
static XrPosef average(const std::vector<XrPosef>& v, float& spreadMm, float& spreadDeg) {
    XrPosef m{{0, 0, 0, 0}, {0, 0, 0}};
    for (auto& p : v) {
        m.position = m.position + p.position * (1.f / v.size());
        auto &a = m.orientation, b = p.orientation, r = v[0].orientation;
        float s = b.x * r.x + b.y * r.y + b.z * r.z + b.w * r.w < 0 ? -1.f : 1.f;
        a.x += s * b.x; a.y += s * b.y; a.z += s * b.z; a.w += s * b.w;
    }
    auto& q = m.orientation; float l = sqrtf(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    q.x /= l; q.y /= l; q.z /= l; q.w /= l;
    spreadMm = spreadDeg = 0;
    for (auto& p : v) { spreadMm = std::max(spreadMm, length(p.position - m.position) * 1000); spreadDeg = std::max(spreadDeg, angleBetween(p.orientation, q)); }
    return m;
}

// If DCS recentres by moving the space it draws in, the cockpit moves along with it at once.
static void followApp(Align& a, const XrPosef& app) {
    if (a.appKnown && (length(app.position - a.app.position) > 0.001f || angleBetween(app.orientation, a.app.orientation) > 0.05f)) {
        XrPosef d = compose(app, inverse(a.app));
        a.at = compose(d, a.at); for (auto& p : a.ring) p = compose(d, p);
        Log("TOUCH DCS moved its space by %.0f mm, yaw %.1f deg: following", length(app.position - a.app.position) * 1000, yawOf(d.orientation));
    }
    a.app = app; a.appKnown = true;
}

// One sample per camera packet. The cockpit's place comes from the camera and the aircraft's attitude; in a turn the
// attitude lags a little, which 4 m from the aircraft's origin is decimetres. A lagging sample also looks tilted, and
// recentring never tilts the cockpit, so tilted samples say nothing. Heading is grid heading: with true heading the
// place wandered by decimetres in flight, with grid heading by millimetres.
static void updateAlign(Align& a, const float* p, uint32_t seq, const XrPosef& head, float dcsIpd, float realIpd) {
    if (seq == a.seq) return;
    a.seq = seq;
    bool still = length(head.position - a.head.position) < 0.002f && angleBetween(head.orientation, a.head.orientation) < 0.25f;
    a.head = head;
    XrVector3f f = unit({p[3], p[4], p[5]}), r = unit(cross(f, {p[6], p[7], p[8]})), u = cross(r, f);
    XrPosef t = compose(head, inverse({fromAxes(r, u, f * -1.f), {p[0], p[1], p[2]}}));
    XrVector3f up = rotate(t.orientation, {0, 1, 0});
    float tilt = sqrtf(up.x * up.x + up.z * up.z) * 180 / PI;
    auto now = Clock::now();
    // while the head moves, packet and head pose are a few ms apart: only a large shift counts, and nothing is learned
    if (tilt > (still ? 0.12f : 2.f)) { a.tilted += still; return; }
    if (a.have && !a.doubt) {
        bool moved = length(t.position - a.at.position) > (still ? 0.02f : 0.08f) || angleBetween(t.orientation, a.at.orientation) > (still ? 1.5f : 8.f);
        if (moved) {
            if (++a.off < 6) return;                   // six in a row: DCS recentred the view, learn again
            Log("TOUCH alignment changed by %.0f mm %.1f deg at %.0f m/s, learning again", length(t.position - a.at.position) * 1000, angleBetween(t.orientation, a.at.orientation), p[18]);
            a.doubt = true; a.doubtAt = now; a.ring.clear(); a.seen = a.tilted = 0;
        } else if (still) a.off = 0;
    }
    if (!still) return;
    a.seen++;
    if (a.ring.size() >= 60) a.ring.erase(a.ring.begin());
    a.ring.push_back(t);
    // the place most samples agree on
    std::vector<XrPosef> best;
    for (auto& c : a.ring) {
        std::vector<XrPosef> near_;
        for (auto& q : a.ring) if (length(q.position - c.position) < 0.008f && angleBetween(q.orientation, c.orientation) < 0.3f) near_.push_back(q);
        if (near_.size() > best.size()) best.swap(near_);
    }
    if (best.size() < 12 || best.size() * 2 < a.ring.size()) return;
    float mm, deg; XrPosef m = average(best, mm, deg);
    bool fresh = !a.have || a.doubt;
    a.at = m;
    if (fresh || now - a.logged > std::chrono::seconds(60)) {
        a.logged = now;
        Log("TOUCH align: offset %.1f %.1f %.1f mm, yaw %.2f, spread %.1f mm %.2f deg, %d of %d samples agree, %d tilted ones dropped, %.0f m/s", m.position.x * 1000, m.position.y * 1000, m.position.z * 1000,
            yawOf(m.orientation), mm, deg, (int)best.size(), (int)a.ring.size(), a.tilted, p[18]);
        if (a.have && fresh) Log("TOUCH learned the new place in %.1f s", std::chrono::duration<float>(now - a.doubtAt).count());
        Log("TOUCH eyes: headset %.1f mm, DCS %.1f mm", realIpd * 1000, dcsIpd * 1000);
        a.tilted = 0;
    }
    a.have = true; a.doubt = false; a.off = 0;
}

static constexpr float kPushR = 0.0065f, kPinchR = 0.010f; // how far beside a control still counts: a button is the size of one on the A-10C II's MFCDs
static bool pinchable(char k) { return k == 'S' || k == 'T' || k == 'K' || k == 'P'; }

// Fingertips nearly touch in a pinch, so their angle is noise; the palm's roll is steady.
static void twist(TouchHand& f, const XrHandJointLocationEXT& palm, XrVector3f axis, Clock::time_point now) {
    if (!(palm.locationFlags & XR_SPACE_LOCATION_ORIENTATION_VALID_BIT)) return;
    XrQuaternionf q = palm.pose.orientation;
    if (!f.rolling) { f.roll = q; f.rolling = true; f.turnAt = now; return; }
    XrQuaternionf d = mul(q, conj(f.roll)); f.roll = q;
    float a = 2 * atan2f(dot({d.x, d.y, d.z}, axis), d.w) * 180 / PI;
    if (a > 180) a -= 360; if (a < -180) a += 360;
    float dt = std::chrono::duration<float>(now - f.turnAt).count(); f.turnAt = now;
    if (dt <= 0 || fabsf(a) > 60) return;              // a jump in tracking, not a turn
    f.raw += a;
    float by = (f.raw - f.smooth) * std::min(1.f, dt * 25); f.smooth += by;
    f.rate += (fabsf(by) / dt - f.rate) * std::min(1.f, dt * 8);
    // slow turns are one to one, quick ones carry up to three times as far; the first 4 degrees come from pinching
    if (fabsf(f.smooth) < 4 && f.turn == 0) return;
    f.turn += by * std::clamp(f.rate / 60, 1.f, 3.f);
}

static void letGo(TouchHand& h) { h.rolling = h.pull = false; h.press = h.grab = h.hot = h.settled = -1; h.had = h.front = h.seen = false; h.pinched = true; h.lastSwitch = -1; }

// A hand is drawn from 6 cm before a control, after a tenth of a second so that one passing by does not flash up,
// and until it has been more than 9 cm away for a third of a second. This only decides what is seen, not what is pressed.
static void showHand(TouchHand& f, float away, Clock::time_point now) {
    if (f.press >= 0 || f.grab >= 0) { f.shown = true; f.since = {}; return; }
    if (f.shown ? away < 0.15f : away > 0.12f) { f.since = {}; return; }
    if (f.since == Clock::time_point{}) f.since = now;
    if (now - f.since >= std::chrono::milliseconds(f.shown ? 330 : 40)) { f.shown = !f.shown; f.since = {}; }
}

static int updateTouch(Session& s, XrTime time, float appIpd, XrSpace app, XrCompositionLayerQuad* out) {
    Touch& t = s.touch;
    if (!t.marks.ready) return 0;
    const bool test = g_cfg.touchTest;
    auto down = [](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; };
    bool key = down('T') && down(VK_CONTROL) && down(VK_SHIFT) && down(VK_MENU);
    if (key && !t.keyWasDown) { t.shown = !t.shown; Log("TOUCH switched %s", t.shown ? "on" : "off"); }
    t.keyWasDown = key;
    auto now = Clock::now();
    auto within = [&](Clock::time_point a, int ms) { return now - a < std::chrono::milliseconds(ms); };
    float cam[20]; uint32_t seq; bool live; int plane;
    {
        std::lock_guard<std::mutex> l(s.worker.mx);
        plane = s.worker.plane;
        live = plane != NO_PLANE && now - s.worker.cduRx < std::chrono::milliseconds(2500);
        s.worker.touchWant = live && t.shown;
        memcpy(cam, s.worker.cam, sizeof cam); seq = s.worker.camSeq;
        if (s.worker.labelFresh) { t.pending.swap(s.worker.labelPx); s.worker.labelFresh = false; }
    }
    XrSpaceLocation loc{XR_TYPE_SPACE_LOCATION};
    XrHandJointLocationEXT j[2][XR_HAND_JOINT_COUNT_EXT]{};
    bool ok[2]{};
    if (!live || !t.shown || s.cdu.open || !locateBody(s, time, loc, j, ok)) {
        for (int h = 0; h < 2; h++) { letGo(t.hand[h]); t.hand[h].shown = false; t.hand[h].since = {}; }
        std::lock_guard<std::mutex> l(s.worker.mx);
        for (auto& o : s.worker.touchOut) o.control = -1;
        return 0;
    }
    if (plane != t.plane) {                            // another cockpit: its place has to be learned afresh
        Log("TOUCH in the %s", kPlaneName[plane]); hudCount("in the aircraft");
        t.plane = plane; t.align = {}; t.align.seq = seq;
        for (auto& f : t.hand) { letGo(f); f.shown = false; f.since = {}; }
    }
    const int first = kPlaneAt[plane], last = kPlaneAt[plane + 1];
    const XrPosef& head = loc.pose;
    float realIpd = g_realIpd > 0 ? g_realIpd.load() : appIpd;
    float dcsIpd = seq && cam[19] > 40 && cam[19] < 90 ? cam[19] / 1000 : appIpd;
    float scale = realIpd / dcsIpd;                    // how much farther than modelled the cockpit looks
    XrSpaceLocation al{XR_TYPE_SPACE_LOCATION}; const XrSpaceLocationFlags valid = XR_SPACE_LOCATION_ORIENTATION_VALID_BIT | XR_SPACE_LOCATION_POSITION_VALID_BIT;
    if (app != XR_NULL_HANDLE && XR_SUCCEEDED(nextLocateSpace(app, s.local, time, &al)) && (al.locationFlags & valid) == valid) followApp(t.align, al.pose);
    if (seq != t.align.seq) updateAlign(t.align, cam, seq, head, dcsIpd, realIpd);

    std::wstring text; XrPosef where = poseAhead(head, 0.8f, -12 * PI / 180, -80 * PI / 180, 80 * PI / 180);
    int n = 0; bool click = false;
    float away[2] = {9, 9};                            // from the thumb or index fingertip to the nearest control, as it looks
    if (t.align.have && t.align.doubt) {               // the old place is wrong now: show and take nothing
        for (int h = 0; h < 2; h++)                    // said only to a hand held up in view, not to one resting on the stick
            if (ok[h] && dot(unit(j[h][XR_HAND_JOINT_INDEX_TIP_EXT].pose.position - head.position), rotate(head.orientation, {0, 0, -1})) > 0.80f) text = L"Lining up again: hold your head still";
        for (int h = 0; h < 2; h++) letGo(t.hand[h]);
    } else if (!t.align.have) {
        if (test) text = seq ? L"Touch test: hold your head still" : L"Touch test: waiting for DCS camera data";
        for (int h = 0; h < 2; h++) letGo(t.hand[h]);
    } else {
        const XrPosef& m = t.align.at;
        std::vector<XrVector3f> at(kTouchCount), dir(kTouchCount); std::vector<float> dist(kTouchCount);
        for (int i = first; i < last; i++) {
            at[i] = m.position + rotate(m.orientation, kTouch[i].at);
            dir[i] = unit(at[i] - head.position); dist[i] = length(at[i] - head.position);
        }
        // Depth is hard to judge in VR, so a control is under the finger when the fingertip covers it as seen
        // from between the eyes, at any depth from a little before the panel to a little beyond where it looks to be.
        auto offBy = [&](int i, XrVector3f p) {
            XrVector3f v = p - head.position; float d = dot(v, dir[i]);
            if (d < 0.82f * dist[i] || d > (scale + 0.15f) * dist[i]) return 9.f;
            return length(v - dir[i] * d) * dist[i] / d;
        };
        // A switch or knob is taken at the tip of the thumb, which stays put while the index finger closes on it,
        // and the hand really has to be at the panel.
        auto atThumb = [&](int i, XrVector3f p) {
            XrVector3f v = p - head.position; float d = dot(v, dir[i]), beyond = d - dist[i] * scale;
            if (d < 0.1f || beyond < -0.045f || beyond > 0.050f) return 9.f;
            return length(v - dir[i] * d) * dist[i] / d;
        };
        for (int h = 0; h < 2; h++) {
            TouchHand& f = t.hand[h];
            if (!ok[h]) { letGo(f); t.restAt[h] = {}; continue; }
            XrVector3f tip = j[h][XR_HAND_JOINT_INDEX_TIP_EXT].pose.position, thumb = j[h][XR_HAND_JOINT_THUMB_TIP_EXT].pose.position;
            float gap = length(tip - thumb);
            for (int i = first; i < last; i++) {
                XrVector3f looks = head.position + dir[i] * (dist[i] * scale);
                away[h] = std::min({away[h], length(tip - looks), length(thumb - looks)});
            }
            XrVector3f grip = thumb + unit(tip - thumb) * std::min(0.005f, gap * 0.5f); // the pad of the thumb
            if (!f.seen) { f.seen = true; f.pinched = gap < 0.030f; } // a hand that arrives closed must open first
            bool was = f.pinched; f.pinched = gap < (was ? 0.042f : 0.030f); // tracking seldom shows them fully closed
            if (f.grab >= 0) {
                char kind = kTouch[f.grab].kind;
                if (!f.pinched) { f.grab = -1; f.hot = -1; f.lastSwitch = -1; f.pull = false; }
                else if (kind != 'S') {
                    // some panels lie nearly flat: hands turn somewhere between the knob's axis and the line of sight
                    XrVector3f axis = rotate(m.orientation, kTouch[f.grab].flip);
                    axis = unit(axis + dir[f.grab] * (dot(axis, dir[f.grab]) < 0 ? -1.f : 1.f));
                    twist(f, j[h][XR_HAND_JOINT_PALM_EXT], axis, now);
                    int before = f.step; bool pulled = f.pull;
                    if (kind == 'T') {                 // selectors: 25 degrees of hand per position
                        while (f.step < 12 && f.smooth > (f.step + 0.7f) * 25) f.step++;
                        while (f.step > -12 && f.smooth < (f.step - 0.7f) * 25) f.step--;
                    } else f.step = (int)lroundf(f.turn * 10);
                    if (kind == 'P') f.pull = dot(f.from - grip, dir[f.grab]) > (f.pull ? 0.010f : 0.020f);
                    click |= (kind == 'T' && f.step != before) || f.pull != pulled;
                }
                else {
                    float d = dot(grip - f.from, rotate(m.orientation, kTouch[f.grab].flip)); int before = f.step;
                    while (f.step < 4 && d > (f.step + 0.7f) * 0.018f) f.step++;
                    while (f.step > -4 && d < (f.step - 0.7f) * 0.018f) f.step--;
                    click |= f.step != before;
                }
                continue;
            }
            int best = -1; float bd = 1; bool closing = f.pinched ? !was : gap < 0.060f;
            for (int i = first; i < last; i++) {
                bool knob = pinchable(kTouch[i].kind), held = f.hot == i;
                float d = test || !knob ? (test || gap > 0.030f ? offBy(i, tip) : 9.f) : closing ? atThumb(i, grip) : 9.f;
                if (d > (test ? 0.022f : knob ? kPinchR : kPushR) + (held ? 0.002f : 0.f)) continue;
                d -= (held ? 0.002f : 0.f) + (!test && gap < 0.040f && knob ? 0.015f : 0.f); // nearly closed: the hand means what is at the thumb, not a button under the finger
                if (d < bd) { bd = d; best = i; }
            }
            // The finger has to come from in front of the panel, also when it is not over the button yet.
            int by = -1; float byOff = 0.045f;
            for (int i = first; i < last; i++) if (kTouch[i].kind == 'B') { float d = offBy(i, tip); if (d < byOff) { byOff = d; by = i; } }
            if (by >= 0) {
                float left = dist[by] * scale - dot(tip - head.position, dir[by]);
                if (left > 0.020f) f.front = true;
                else if (left < 0.004f && best < 0 && f.front) {
                    f.front = false;
                    if (!test && gap > 0.030f && byOff < 0.022f && t.misses++ < 100) Log("TOUCH miss: %.1f mm beside %s", byOff * 1000, kTouch[by].name);
                }
            }
            if (t.diags < 200 && !within(t.diagAt[h], 5000)) { // why a finger near the panel finds nothing
                int k = -1; float kd = 0.06f, reach = 0;
                for (int i = first; i < last; i++) {
                    XrVector3f v = tip - head.position; float d = dot(v, dir[i]), o = d > 0.3f ? length(v - dir[i] * d) * dist[i] / d : 9.f;
                    if (o < kd) { kd = o; k = i; reach = d / dist[i]; }
                }
                if (k >= 0) {
                    t.diagAt[h] = now; t.diags++;
                    Log("TOUCH %s finger near %s: %.0f mm beside it, reached %.0f%% (counts from 82%%, looks to be at %.0f%%), thumb gap %.0f mm", h ? "right" : "left", kTouch[k].name, kd * 1000, reach * 100, scale * 100, gap * 1000);
                }
            }
            if (f.press >= 0) {
                float d = dot(tip - head.position, dir[f.press]);
                f.peak = std::max(f.peak, d);
                if (d < f.peak - 0.010f || offBy(f.press, tip) > 0.04f) { f.press = -1; f.settled = -1; f.front = false; f.stillAt = now; f.stillTip = tip; }
                f.tip = tip; f.depth = d;
                continue;
            }
            if (best != f.hot) { f.hot = best; f.hotAt = now; f.settled = -1; f.stillAt = now; f.stillTip = tip; f.had = false; }
            if (best >= 0) {
                char kind = kTouch[best].kind; float d = dot(tip - head.position, dir[best]), seen = dist[best] * scale;
                if (test) {                            // resting the fingertip for a second notes how far off it is
                    if (t.restAt[h] == Clock::time_point{} || length(tip - t.rest[h]) > (t.noted[h] ? 0.03f : 0.008f)) { t.rest[h] = tip; t.restAt[h] = now; t.noted[h] = false; }
                    else if (!t.noted[h] && !within(t.restAt[h], 1000)) {
                        t.noted[h] = click = true;
                        XrVector3f o = rotate(conj(m.orientation), tip - (head.position + dir[best] * seen));
                        Log("TOUCH rest %s hand on %s: finger off by right %.1f up %.1f back %.1f mm, reached %.0f%% of the model distance", h ? "right" : "left",
                            kTouch[best].name, o.x * 1000, o.y * 1000, o.z * 1000, d / dist[best] * 100);
                    }
                } else if (pinchable(kind)) {          // what is between the fingers as they close is what gets taken
                    f.lastSwitch = best; f.lastSwitchAt = now;
                } else if (kind == 'B' && gap > 0.030f && t.align.sure()) {
                    bool pointing = dot(tip - j[h][XR_HAND_JOINT_MIDDLE_TIP_EXT].pose.position, dir[best]) > 0.010f;
                    if (length(tip - f.stillTip) > 0.006f) { f.stillTip = tip; f.stillAt = now; }
                    else if (!within(f.stillAt, 120) && d > seen - 0.045f) { f.settled = best; f.settleAt = now; f.settleTip = tip; f.settleDepth = d; }
                    XrVector3f moved = tip - f.settleTip; float ahead = d - f.settleDepth;
                    bool jab = f.settled == best && within(f.settleAt, 400) && d > seen - 0.045f && ahead > 0.012f && length(moved - dir[best] * dot(moved, dir[best])) < 0.012f;
                    bool through = f.front && f.had && !within(f.hotAt, 25) && d >= seen - 0.004f && d - f.depth > 0.5f * length(tip - f.tip);
                    if (d >= seen + 0.010f) f.front = false;
                    if (pointing && (jab || through)) {
                        f.press = best; f.front = false; f.peak = d; f.id = ++g_touchId; click = true;
                        Log("TOUCH push %s (%s, %.0f%% of the model distance)", kTouch[best].name, jab ? "jab" : "through", d / dist[best] * 100);
                    }
                }
                f.depth = d; f.had = true;
            }
            f.tip = tip;
            if (!test && f.pinched && !was && f.lastSwitch >= 0 && within(f.lastSwitchAt, 150) && t.align.sure()) {
                f.grab = f.hot = f.lastSwitch; f.step = 0; f.from = grip; f.rolling = f.pull = false; f.raw = f.smooth = f.turn = f.rate = 0; f.id = ++g_touchId; click = true;
                Log("TOUCH pinch %s", kTouch[f.grab].name);
            }
        }
        for (int h = 0; h < 2; h++) showHand(t.hand[h], away[h], now);
        // in normal use only the control in hand's reach is marked: the hand is within 4 cm of where it looks to be
        auto reached = [&](const TouchHand& f) { return f.press >= 0 || f.grab >= 0 || (f.hot >= 0 && (test || f.shown) && (test || pinchable(kTouch[f.hot].kind) || dot(f.tip - head.position, dir[f.hot]) > dist[f.hot] * scale - 0.040f)); };
        std::vector<HandView::Mark> marks;
        if (!test) for (auto& f : t.hand) {
            int i = f.press >= 0 ? f.press : f.grab >= 0 ? f.grab : f.hot;
            if (reached(f) && kTouch[i].kind != 'R' && kTouch[i].kind != 'X') marks.push_back({at[i], f.press >= 0 || f.grab >= 0 ? HandView::HELD : HandView::BUBBLE, pinchable(kTouch[i].kind) ? 0.008f : kPushR});
        }
        if (test) for (int i = first; i < last; i++) {
            int look = kTouch[i].kind == 'B' ? HandView::PUSH : pinchable(kTouch[i].kind) ? HandView::FLIP : HandView::OFF;
            for (auto& f : t.hand) {
                if (f.hot == i) look = std::max(look, (int)(f.settled == i && within(f.settleAt, 200) ? HandView::READY : HandView::HOT));
                if (f.press == i || f.grab == i) look = HandView::DOWN;
            }
            if (look >= 0) marks.push_back({at[i], look});
        }
        if (!marks.empty()) n += t.marks.marks(s.ctx.Get(), s.local, head, dcsIpd, realIpd, marks, out + n);
        bool near0 = reached(t.hand[0]), near1 = reached(t.hand[1]);
        int lead = near1 && t.hand[1].hot >= 0 && t.hand[0].grab < 0 && t.hand[0].press < 0 ? 1 : near0 && t.hand[0].hot >= 0 ? 0 : near1 && t.hand[1].hot >= 0 ? 1 : -1;
        if (lead >= 0) {
            const TouchHand& f = t.hand[lead]; const TouchPoint& p = kTouch[f.hot];
            text = p.label;
            if (!test && f.grab < 0) text += p.kind == 'S' ? L"  •  pinch" : pinchable(p.kind) ? L"  •  pinch and twist" : p.kind == 'R' ? L"  •  not yet" : p.kind == 'X' ? L"  •  locked" : L"";
            if (f.grab >= 0) text += p.kind == 'S' ? L"  •  move to flip" : p.kind == 'P' ? (f.pull ? L"  •  pulled" : L"  •  twist or pull") : L"  •  twist";
            where.position = j[lead][XR_HAND_JOINT_INDEX_TIP_EXT].pose.position + rotate(head.orientation, {0, 0.05f, 0});
            where.orientation = uprightAlong(unit(where.position - head.position), 0, -80 * PI / 180, 80 * PI / 180);
        }
    }
    for (int h = 0; h < 2; h++) if (!ok[h] || away[h] > 8) { t.hand[h].shown = false; t.hand[h].since = {}; } // lost, or no place known
    if (t.hand[0].shown || t.hand[1].shown || test) {
        const XrHandJointLocationEXT* show[2]{}; bool drawn[2];
        for (int h = 0; h < 2; h++) if ((t.hand[h].shown || test) && ok[h] && fullHand(j[h])) show[h] = j[h];
        n += s.hands.draw(s.ctx.Get(), s.local, head, realIpd, show, out + n, drawn);
    }
    {
        std::lock_guard<std::mutex> l(s.worker.mx);
        s.worker.touchLabel = text; s.worker.wantClick |= click;
        for (int h = 0; h < 2; h++) {
            const TouchHand& f = t.hand[h];
            s.worker.touchOut[h] = {f.id, f.press >= 0 ? f.press : f.grab, f.grab >= 0 ? f.step : 0, f.grab >= 0 && f.pull};
        }
    }
    if (!t.pending.empty() && t.label.upload(s.ctx.Get(), t.pending)) t.pending.clear();
    if (!text.empty() && t.label.valid) out[n++] = quad(s, t.label, where, 0.26f, 0.26f * LABEL_H / LABEL_W);
    return n;
}

static double msSince(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static double g_submitMs;                              // DCS ends frames from one thread
static XrResult submitFrame(XrSession h, const XrFrameEndInfo* info) {
    auto t = Clock::now();
    XrResult r = nextEndFrame(h, info);
    g_submitMs = msSince(t);
    return r;
}

static XrResult endFrame(XrSession h, const XrFrameEndInfo* info) {
    if (info && info->layerCount > 0) {
        std::unique_lock<std::mutex> l(g_mx);
        if (g_s && g_s->handle == h && g_s->ready) {
            if (g_cfg.probe) g_probe.frame(info->displayTime, g_s->local, g_s->view);
            XrSpace app = XR_NULL_HANDLE;
            float ipd = 0;                             // from the eyes DCS just rendered
            for (uint32_t i = 0; i < info->layerCount && !ipd; i++) {
                auto* p = (const XrCompositionLayerProjection*)info->layers[i];
                if (p && p->type == XR_TYPE_COMPOSITION_LAYER_PROJECTION && p->viewCount >= 2) {
                    ipd = length(p->views[1].pose.position - p->views[0].pose.position);
                    app = p->space;
                }
            }
            if (ipd < 0.045f || ipd > 0.085f) ipd = 0.063f;
            float eyes = g_realIpd > 0 ? g_realIpd.load() : ipd; // hands are real, so they need the real eyes
            XrCompositionLayerQuad q[12];
            int n = updateCdu(*g_s, info->displayTime, eyes, app, q);
            n += updateTouch(*g_s, info->displayTime, ipd, app, q + n);
            n += updateRadial(*g_s, info->displayTime, q + n);
            if (n) {
                std::vector<const XrCompositionLayerBaseHeader*> v(info->layers, info->layers + info->layerCount);
                for (int i = 0; i < n; i++) v.push_back((const XrCompositionLayerBaseHeader*)&q[i]);
                XrFrameEndInfo e = *info;
                e.layerCount = (uint32_t)v.size(); e.layers = v.data();
                XrResult r = submitFrame(h, &e);
                if (XR_SUCCEEDED(r)) return r;
                // Never let the radial break the game: turn off for this session.
                Log("xrEndFrame rejected the radial (%d); radial disabled", r);
                g_s->ready = false;
                return r;
            }
        }
    }
    return submitFrame(h, info);
}

static XrResult XRAPI_CALL my_xrEndFrame(XrSession h, const XrFrameEndInfo* info) {
    if (!g_perf.on) return endFrame(h, info);
    auto t = Clock::now();
    XrResult r = endFrame(h, info);
    double all = msSince(t);
    g_perf.endThread = GetCurrentThreadId();
    float pitch = 0, yaw = 0;                          // where the head points, relative to the cockpit
    for (uint32_t i = 0; info && i < info->layerCount; i++) {
        auto* p = (const XrCompositionLayerProjection*)info->layers[i];
        if (!p || p->type != XR_TYPE_COMPOSITION_LAYER_PROJECTION || !p->viewCount) continue;
        XrVector3f d = rotate(p->views[0].pose.orientation, {0, 0, -1});
        pitch = asinf(std::clamp(d.y, -1.f, 1.f)) * 180 / PI; yaw = atan2f(d.x, -d.z) * 180 / PI; break;
    }
    std::lock_guard<std::mutex> l(g_perf.mx);
    if (g_perf.lastEnd != Clock::time_point{}) {
        g_perf.gap.push_back((float)std::chrono::duration<double, std::milli>(t - g_perf.lastEnd).count());
        g_perf.ownMs += all - g_submitMs; g_perf.subMs += g_submitMs;
    }
    g_perf.lastEnd = t; g_perf.pitch = pitch; g_perf.yaw = yaw;
    return r;
}

static XrResult XRAPI_CALL my_xrWaitFrame(XrSession h, const XrFrameWaitInfo* wi, XrFrameState* st) {
    if (!g_perf.on) return nextWaitFrame(h, wi, st);
    auto t = Clock::now();
    XrResult r = nextWaitFrame(h, wi, st);
    double ms = msSince(t);
    g_perf.waitThread = GetCurrentThreadId();
    std::lock_guard<std::mutex> l(g_perf.mx);
    g_perf.waitMs += ms;
    return r;
}

static XrResult XRAPI_CALL my_xrLocateViews(XrSession h, const XrViewLocateInfo* li, XrViewState* st, uint32_t cap, uint32_t* n, XrView* v) {
    XrResult r = nextLocateViews(h, li, st, cap, n, v);
    if (XR_SUCCEEDED(r) && cap >= 2 && v && n && *n >= 2 && st && (st->viewStateFlags & XR_VIEW_STATE_POSITION_VALID_BIT)) {
        float d = length(v[1].pose.position - v[0].pose.position);
        if (d > 0.045f && d < 0.085f) g_realIpd = d;
    }
    return r;
}

static XrResult XRAPI_CALL my_xrDestroyInstance(XrInstance i) {
    { std::lock_guard<std::mutex> l(g_mx); perfStop(); destroySession(); }
    return nextDestroyInstance(i);
}

static XrResult XRAPI_CALL my_xrGetInstanceProcAddr(XrInstance i, const char* name, PFN_xrVoidFunction* fn) {
    if (!nextGIPA) return XR_ERROR_HANDLE_INVALID;
    XrResult r = nextGIPA(i, name, fn);
    if (XR_FAILED(r) || !g_enabled) return r;
#define HOOK(f) if (!strcmp(name, #f)) *fn = (PFN_xrVoidFunction)my_##f
    HOOK(xrCreateSession); HOOK(xrDestroySession); HOOK(xrEndFrame); HOOK(xrDestroyInstance);
    if (g_pic.on) { HOOK(xrCreateSwapchain); HOOK(xrDestroySwapchain); HOOK(xrAcquireSwapchainImage); HOOK(xrReleaseSwapchainImage); }
#undef HOOK
    if (nextWaitFrame && !strcmp(name, "xrWaitFrame")) *fn = (PFN_xrVoidFunction)my_xrWaitFrame;
    if (nextLocateViews && !strcmp(name, "xrLocateViews")) *fn = (PFN_xrVoidFunction)my_xrLocateViews;
    return r;
}

static bool wantedProcess() {
    wchar_t p[MAX_PATH]{};
    GetModuleFileNameW(nullptr, p, MAX_PATH);
    const wchar_t* b = wcsrchr(p, L'\\');
    return !_wcsicmp(b ? b + 1 : p, L"DCS.exe") || GetEnvironmentVariableW(L"GAZERADIO_FORCE", nullptr, 0) > 0;
}

static XrResult XRAPI_CALL my_xrCreateApiLayerInstance(const XrInstanceCreateInfo* info, const XrApiLayerCreateInfo* li, XrInstance* inst) {
    if (!li || !li->nextInfo || !li->nextInfo->nextCreateApiLayerInstance) return XR_ERROR_INITIALIZATION_FAILED;
    XrApiLayerCreateInfo n = *li;
    n.nextInfo = li->nextInfo->next;
    nextGIPA = li->nextInfo->nextGetInstanceProcAddr;
    XrResult r = li->nextInfo->nextCreateApiLayerInstance(info, &n, inst);
    if (XR_FAILED(r)) return r;
    g_enabled = false;
    if (!wantedProcess()) return r;
    bool ok = true;
    auto get = [&](const char* name, auto& fn) {
        PFN_xrVoidFunction f = nullptr;
        if (XR_FAILED(nextGIPA(*inst, name, &f)) || !f) { Log("missing %s", name); ok = false; }
        fn = (std::remove_reference_t<decltype(fn)>)f;
    };
    get("xrCreateSession", nextCreateSession); get("xrDestroySession", nextDestroySession);
    get("xrDestroyInstance", nextDestroyInstance); get("xrEndFrame", nextEndFrame);
    get("xrCreateReferenceSpace", nextCreateReferenceSpace); get("xrDestroySpace", nextDestroySpace);
    get("xrLocateSpace", nextLocateSpace); get("xrEnumerateSwapchainFormats", nextEnumerateSwapchainFormats);
    get("xrCreateSwapchain", nextCreateSwapchain); get("xrDestroySwapchain", nextDestroySwapchain);
    get("xrEnumerateSwapchainImages", nextEnumerateSwapchainImages); get("xrAcquireSwapchainImage", nextAcquire);
    get("xrWaitSwapchainImage", nextWait); get("xrReleaseSwapchainImage", nextRelease);
    g_enabled = ok;
    auto opt = [&](const char* name, auto& fn) {
        PFN_xrVoidFunction f = nullptr;
        if (XR_FAILED(nextGIPA(*inst, name, &f))) f = nullptr;
        fn = (std::remove_reference_t<decltype(fn)>)f;
    };
    opt("xrGetSystemProperties", nextGetSystemProperties); opt("xrCreateHandTrackerEXT", nextCreateHandTracker);
    opt("xrLocateViews", nextLocateViews); opt("xrWaitFrame", nextWaitFrame);
    g_perf.mainThread = GetCurrentThreadId();        // DCS starts OpenXR from its main thread
    opt("xrDestroyHandTrackerEXT", nextDestroyHandTracker); opt("xrLocateHandJointsEXT", nextLocateHandJoints);
    Log("instance created for %s, radial %s", info->applicationInfo.applicationName, ok ? "on" : "off");
    hudStart(); picStart();
    return r;
}

extern "C" __declspec(dllexport) XrResult XRAPI_CALL xrNegotiateLoaderApiLayerInterface(
    const XrNegotiateLoaderInfo* li, const char* name, XrNegotiateApiLayerRequest* rq) {
    if (!li || !rq || (name && strcmp(name, kLayerName)) ||
        li->structType != XR_LOADER_INTERFACE_STRUCT_LOADER_INFO || rq->structType != XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST ||
        li->minInterfaceVersion > XR_CURRENT_LOADER_API_LAYER_VERSION || li->maxInterfaceVersion < XR_CURRENT_LOADER_API_LAYER_VERSION)
        return XR_ERROR_INITIALIZATION_FAILED;
    rq->layerInterfaceVersion = XR_CURRENT_LOADER_API_LAYER_VERSION;
    rq->layerApiVersion = XR_API_VERSION_1_0;
    rq->getInstanceProcAddr = my_xrGetInstanceProcAddr;
    rq->createApiLayerInstance = my_xrCreateApiLayerInstance;
    return XR_SUCCESS;
}

BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID) {
    if (why == DLL_PROCESS_ATTACH) { g_module = h; DisableThreadLibraryCalls(h); }
    return TRUE;
}

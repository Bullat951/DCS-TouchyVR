#include <atomic>
// Loads gazeradio.dll against a mock OpenXR runtime with real D3D11 textures, plays the
// Lua side over UDP, scripts head poses and saves what the radial looks like.
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>
#define XR_USE_PLATFORM_WIN32
#define XR_USE_GRAPHICS_API_D3D11
#include <openxr.h>
#include <openxr_platform.h>
#include <openxr_loader_negotiation.h>
using Microsoft::WRL::ComPtr;

static ComPtr<ID3D11Device> dev; static ComPtr<ID3D11DeviceContext> ctx;
struct SC { std::vector<ComPtr<ID3D11Texture2D>> t; uint32_t next = 0; int held = -1, last = -1; bool waited = false; UINT w, h; };
static int liveSC, liveSpace, protoErr; static XrPosef head{{0,0,0,1},{0,0,0}}, appAt{{0,0,0,1},{0,0,0}};
static std::vector<XrCompositionLayerQuad> quads; static uint32_t layerCount; static int64_t g_fmt = 91;
#define ERRP(m) (printf("PROTOCOL: %s\n", m), protoErr++, XR_ERROR_CALL_ORDER_INVALID)

static XrResult XRAPI_CALL mCreateSession(XrInstance, const XrSessionCreateInfo*, XrSession* s) { *s = (XrSession)0x10; return XR_SUCCESS; }
static XrResult XRAPI_CALL mDestroySession(XrSession) { return XR_SUCCESS; }
static XrResult XRAPI_CALL mDestroyInstance(XrInstance) { return XR_SUCCESS; }
static XrResult XRAPI_CALL mCreateRef(XrSession, const XrReferenceSpaceCreateInfo* i, XrSpace* s) { liveSpace++; *s = (XrSpace)(uintptr_t)(0x100 + i->referenceSpaceType); return XR_SUCCESS; }
static XrResult XRAPI_CALL mDestroySpace(XrSpace) { liveSpace--; return XR_SUCCESS; }
static XrResult XRAPI_CALL mLocate(XrSpace sp, XrSpace, XrTime, XrSpaceLocation* l) { l->pose = sp == (XrSpace)0x500 ? appAt : head; l->locationFlags = 15; return XR_SUCCESS; }
static XrResult XRAPI_CALL mFormats(XrSession, uint32_t c, uint32_t* n, int64_t* f) { *n = 2; if (c) { f[0] = 10; f[1] = g_fmt; } return XR_SUCCESS; }
static XrResult XRAPI_CALL mCreateSC(XrSession, const XrSwapchainCreateInfo* i, XrSwapchain* o) {
    auto* s = new SC; s->w = i->width; s->h = i->height;
    D3D11_TEXTURE2D_DESC d{i->width, i->height, 1, 1, g_fmt == 91 ? DXGI_FORMAT_B8G8R8A8_TYPELESS : DXGI_FORMAT_R8G8B8A8_TYPELESS, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET, 0, 0};
    for (int k = 0; k < 3; k++) { ComPtr<ID3D11Texture2D> t; if (FAILED(dev->CreateTexture2D(&d, nullptr, &t))) return XR_ERROR_RUNTIME_FAILURE; s->t.push_back(t); }
    liveSC++; *o = (XrSwapchain)s; return XR_SUCCESS;
}
static XrResult XRAPI_CALL mDestroySC(XrSwapchain s) { delete (SC*)s; liveSC--; return XR_SUCCESS; }
static XrResult XRAPI_CALL mImages(XrSwapchain h, uint32_t c, uint32_t* n, XrSwapchainImageBaseHeader* b) { auto* s = (SC*)h; *n = 3; if (c) for (int i = 0; i < 3; i++) ((XrSwapchainImageD3D11KHR*)b)[i].texture = s->t[i].Get(); return XR_SUCCESS; }
static XrResult XRAPI_CALL mAcq(XrSwapchain h, const XrSwapchainImageAcquireInfo*, uint32_t* i) { auto* s = (SC*)h; if (s->held >= 0) return ERRP("double acquire"); s->held = *i = s->next++ % 3; s->waited = false; return XR_SUCCESS; }
static int waitTimeouts;
static XrResult XRAPI_CALL mWait(XrSwapchain h, const XrSwapchainImageWaitInfo*) { auto* s = (SC*)h; if (s->held < 0) return ERRP("wait without acquire"); if (waitTimeouts > 0) { waitTimeouts--; return XR_TIMEOUT_EXPIRED; } s->waited = true; return XR_SUCCESS; }
static XrResult XRAPI_CALL mRel(XrSwapchain h, const XrSwapchainImageReleaseInfo*) { auto* s = (SC*)h; if (s->held < 0 || !s->waited) return ERRP("release without wait"); s->last = s->held; s->held = -1; return XR_SUCCESS; }
static XrResult XRAPI_CALL mEnd(XrSession, const XrFrameEndInfo* e) {
    quads.clear(); layerCount = e->layerCount;
    for (uint32_t i = 0; i < e->layerCount; i++) if (e->layers[i]->type == XR_TYPE_COMPOSITION_LAYER_QUAD) {
        auto q = *(const XrCompositionLayerQuad*)e->layers[i];
        if (((SC*)q.subImage.swapchain)->last < 0) ERRP("quad uses a swapchain never released");
        quads.push_back(q);
    }
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL mViews(XrSession, const XrViewLocateInfo*, XrViewState* st, uint32_t c, uint32_t* n, XrView* v) { *n = 2; st->viewStateFlags = 15; if (c >= 2) { v[0].pose = v[1].pose = head; v[0].pose.position.x -= 0.032f; v[1].pose.position.x += 0.032f; } return XR_SUCCESS; }
static int liveHands; static bool handsOn, touchOn, pressOn, hornetOn, perfOn; static float subHalf = 0.032f;
static XrResult XRAPI_CALL mSys(XrInstance, XrSystemId, XrSystemProperties* p) { ((XrSystemHandTrackingPropertiesEXT*)p->next)->supportsHandTracking = XR_TRUE; return XR_SUCCESS; }
static XrResult XRAPI_CALL mMkHand(XrSession, const XrHandTrackerCreateInfoEXT* i, XrHandTrackerEXT* h) { liveHands++; *h = (XrHandTrackerEXT)(uintptr_t)i->hand; return XR_SUCCESS; }
static XrResult XRAPI_CALL mRmHand(XrHandTrackerEXT) { liveHands--; return XR_SUCCESS; }
// a right hand pointing, millimetres from the wrist: right, up, forward, radius
static const float kPose[26][4] = {{0,2,65,12},{0,0,0,20},{-25,-10,30,14},{-45,-18,60,12},{-42,-25,90,10},{-30,-28,112,8},
    {-18,0,35,13},{-24,5,95,10},{-25,3,140,8.5f},{-25,0,165,7.5f},{-25,-4,188,7},{-4,2,35,13},{-3,7,98,10},{-3,-25,130,8.5f},{-3,-50,112,7.5f},{-3,-48,90,7},
    {8,1,33,13},{15,4,92,10},{16,-26,122,8.5f},{16,-48,104,7.5f},{15,-46,84,7},{20,-2,30,12},{32,-2,82,9},{33,-24,105,7.5f},{33,-40,90,7},{32,-38,74,6.5f}};
static float handPitch = 0.5f, handTurn = 0; static float gapMm = 45; static bool fullHand, bothHands; static int gesture; // 0 pointing, 1 thumb on index, 2 middle finger as far forward
static XrVector3f jTip, jMid{0, 0, 9}, jThumb; static XrPosef jPalm{{0,0,0,1},{0,0,0}}; static bool handSeen = true;
static XrResult XRAPI_CALL mHand(XrHandTrackerEXT h, const XrHandJointsLocateInfoEXT*, XrHandJointLocationsEXT* o) {
    o->isActive = handSeen && (bothHands || h == (XrHandTrackerEXT)(uintptr_t)XR_HAND_RIGHT_EXT);
    for (uint32_t i = 0; i < o->jointCount; i++) { o->jointLocations[i].locationFlags = 15; o->jointLocations[i].pose = jPalm; }
    if (fullHand) {
        float m = h == (XrHandTrackerEXT)(uintptr_t)XR_HAND_RIGHT_EXT ? 1.f : -1.f, c = cosf(handPitch), s = sinf(handPitch); // pitched up 29 degrees, reaching from below
        for (int i = 0; i < 26; i++) {
            float x = (kPose[i][0] + 25) * m / 1000, u = (kPose[i][1] + 4) / 1000, f = (kPose[i][2] - 188) / 1000;
            o->jointLocations[i].pose.position = {jTip.x + x - (m < 0 ? 0.12f : 0.f), jTip.y + u * c + f * s, jTip.z + u * s - f * c};
            if (handTurn) { auto& p = o->jointLocations[i].pose.position; XrVector3f v{p.x - jTip.x, p.y - jTip.y, p.z - jTip.z}; float a = cosf(handTurn), b = sinf(handTurn); p = {jTip.x + v.x * a + v.z * b, jTip.y + v.y, jTip.z - v.x * b + v.z * a}; }
            o->jointLocations[i].radius = kPose[i][3] / 1000;
        }
        if (gesture == 1) o->jointLocations[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position = {jTip.x, jTip.y - 0.01f, jTip.z};
        if (gesture >= 3) {                            // 3 thumb on middle finger, 4 thumb gapMm below the index finger, 5 all three together
            XrVector3f th{jTip.x, jTip.y - (gesture == 4 ? gapMm : gesture == 5 ? 10.f : 50.f) / 1000, jTip.z};
            o->jointLocations[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position = th;
            if (gesture != 4) o->jointLocations[XR_HAND_JOINT_MIDDLE_TIP_EXT].pose.position = {th.x, th.y - 0.012f, th.z};
        }
        if (gesture == 2) o->jointLocations[XR_HAND_JOINT_MIDDLE_TIP_EXT].pose.position = {jTip.x, jTip.y - 0.02f, jTip.z};
        return XR_SUCCESS;
    }
    o->jointLocations[XR_HAND_JOINT_INDEX_TIP_EXT].pose.position = jTip;
    o->jointLocations[XR_HAND_JOINT_MIDDLE_TIP_EXT].pose.position = jMid;
    o->jointLocations[XR_HAND_JOINT_THUMB_TIP_EXT].pose.position = jThumb;
    return XR_SUCCESS;
}
static XrResult XRAPI_CALL mWaitFrame(XrSession, const XrFrameWaitInfo*, XrFrameState* s) { Sleep(5); s->shouldRender = XR_TRUE; return XR_SUCCESS; }
static XrResult XRAPI_CALL mGIPA(XrInstance, const char* n, PFN_xrVoidFunction* f) {
    struct { const char* n; void* f; } t[] = {{"xrCreateSession", mCreateSession}, {"xrDestroySession", mDestroySession}, {"xrDestroyInstance", mDestroyInstance}, {"xrEndFrame", mEnd},
        {"xrCreateReferenceSpace", mCreateRef}, {"xrDestroySpace", mDestroySpace}, {"xrLocateSpace", mLocate}, {"xrEnumerateSwapchainFormats", mFormats}, {"xrCreateSwapchain", mCreateSC},
        {"xrDestroySwapchain", mDestroySC}, {"xrEnumerateSwapchainImages", mImages}, {"xrAcquireSwapchainImage", mAcq}, {"xrWaitSwapchainImage", mWait}, {"xrReleaseSwapchainImage", mRel}, {"xrLocateViews", mViews}};
    for (auto& e : t) if (!strcmp(e.n, n)) { *f = (PFN_xrVoidFunction)e.f; return XR_SUCCESS; }
    struct { const char* n; void* f; } o[] = {{"xrGetSystemProperties", mSys}, {"xrCreateHandTrackerEXT", mMkHand}, {"xrDestroyHandTrackerEXT", mRmHand}, {"xrLocateHandJointsEXT", mHand}};
    if (perfOn && !strcmp(n, "xrWaitFrame")) { *f = (PFN_xrVoidFunction)mWaitFrame; return XR_SUCCESS; }
    if (handsOn) for (auto& e : o) if (!strcmp(e.n, n)) { *f = (PFN_xrVoidFunction)e.f; return XR_SUCCESS; }
    *f = nullptr; return XR_ERROR_FUNCTION_UNSUPPORTED;
}
static XrResult XRAPI_CALL mCreateInst(const XrInstanceCreateInfo*, const XrApiLayerCreateInfo* i, XrInstance* o) { if (i->nextInfo) ERRP("layer chain not advanced"); *o = (XrInstance)1; return XR_SUCCESS; }

static int checks;
static void check(const char* n, bool ok) { printf("%s %s\n", ok ? "ok  " : "FAIL", n); if (!ok) exit(1); checks++; }

static std::vector<uint8_t> readback(XrSwapchain h) {
    auto* s = (SC*)h; D3D11_TEXTURE2D_DESC d; s->t[s->last]->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&d, nullptr, &t); ctx->CopyResource(t.Get(), s->t[s->last].Get());
    D3D11_MAPPED_SUBRESOURCE m{}; ctx->Map(t.Get(), 0, D3D11_MAP_READ, 0, &m);
    std::vector<uint8_t> p(s->w * s->h * 4);
    for (UINT y = 0; y < s->h; y++) memcpy(&p[y * s->w * 4], (uint8_t*)m.pData + y * m.RowPitch, s->w * 4);
    ctx->Unmap(t.Get(), 0); return p;
}
static float lin(uint8_t v) { static float t[256]; if (!t[255]) for (int i = 0; i < 256; i++) { float c = i / 255.f; t[i] = c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f); } return t[v]; }
static uint8_t enc(float c) { c = std::clamp(c, 0.f, 1.f); return (uint8_t)(255 * (c <= 0.0031308f ? c * 12.92f : 1.055f * powf(c, 1 / 2.4f) - 0.055f) + 0.5f); }
static void savePng(const wchar_t* path, std::vector<uint8_t> p, UINT w, UINT h) {
    if (g_fmt == 29) for (size_t i = 0; i < p.size(); i += 4) std::swap(p[i], p[i + 2]);
    for (size_t i = 0; i < p.size(); i += 4) for (int c = 0; c < 3; c++) p[i + c] = enc(lin(p[i + c]) + lin(c == 0 ? 95 : c == 1 ? 90 : 85) * (255 - p[i + 3]) / 255.f); // over sky
    for (size_t i = 3; i < p.size(); i += 4) p[i] = 255;
    ComPtr<IWICImagingFactory> f; CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f));
    ComPtr<IWICStream> st; f->CreateStream(&st); st->InitializeFromFilename(path, GENERIC_WRITE);
    ComPtr<IWICBitmapEncoder> e; f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &e); e->Initialize(st.Get(), WICBitmapEncoderNoCache);
    ComPtr<IWICBitmapFrameEncode> fr; e->CreateNewFrame(&fr, nullptr); fr->Initialize(nullptr); fr->SetSize(w, h);
    WICPixelFormatGUID g = GUID_WICPixelFormat32bppBGRA; fr->SetPixelFormat(&g); fr->WritePixels(h, w * 4, (UINT)p.size(), p.data()); fr->Commit(); e->Commit();
}

static SOCKET rx, tx; static PFN_xrEndFrame endFrame;
static void sendMenu(const std::string& s) { send(tx, s.data(), (int)s.size(), 0); }
static double maxMs;
// look at clock angle deg, off degrees from straight ahead
static void look(float deg, float off) {
    float a = deg * 3.14159265f / 180, o = off * 3.14159265f / 360;
    head.orientation = {sinf(o) * cosf(a), -sinf(o) * sinf(a), 0, cosf(o)};
}
static std::string frames(int n, const std::string& keepAlive = "") {
    std::string last; char b[128];
    for (int i = 0; i < n; i++) {
        if (!keepAlive.empty() && i % 10 == 0) sendMenu(keepAlive);
        XrCompositionLayerProjection p{XR_TYPE_COMPOSITION_LAYER_PROJECTION};
        XrCompositionLayerProjectionView pv[2]{}; pv[0].pose.position.x = -subHalf; pv[1].pose.position.x = subHalf; p.viewCount = 2; p.views = pv; p.space = (XrSpace)0x500;
        const XrCompositionLayerBaseHeader* l[] = {(XrCompositionLayerBaseHeader*)&p};
        XrFrameEndInfo e{XR_TYPE_FRAME_END_INFO}; e.displayTime = 1; e.layerCount = 1; e.layers = l;
        LARGE_INTEGER t0, t1, f; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&t0);
        endFrame((XrSession)0x10, &e);
        QueryPerformanceCounter(&t1); maxMs = std::max(maxMs, (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart);
        Sleep(11);
        int k; while ((k = recv(rx, b, 127, 0)) > 0) last.assign(b, k);
    }
    return last;
}

// What one eye sees: every submitted quad, ray cast and blended in order.
static XrVector3f rot(XrQuaternionf q, XrVector3f v) {
    XrVector3f t{2 * (q.y * v.z - q.z * v.y), 2 * (q.z * v.x - q.x * v.z), 2 * (q.x * v.y - q.y * v.x)};
    return {v.x + q.w * t.x + q.y * t.z - q.z * t.y, v.y + q.w * t.y + q.z * t.x - q.x * t.z, v.z + q.w * t.z + q.x * t.y - q.y * t.x};
}
static float wide = 1; // 1 = 53 degrees across
static std::vector<uint8_t> eyeView(int eye, int n) {
    std::vector<uint8_t> o(n * n * 4);
    float ex = eye ? 0.032f : -0.032f;
    for (auto& q : quads) {
        if (q.eyeVisibility != XR_EYE_VISIBILITY_BOTH && q.eyeVisibility != (eye ? XR_EYE_VISIBILITY_RIGHT : XR_EYE_VISIBILITY_LEFT)) continue;
        auto px = readback(q.subImage.swapchain); int sw = ((SC*)q.subImage.swapchain)->w; auto r = q.subImage.imageRect;
        XrQuaternionf inv{-q.pose.orientation.x, -q.pose.orientation.y, -q.pose.orientation.z, q.pose.orientation.w};
        XrVector3f e = rot(inv, {ex - q.pose.position.x, -q.pose.position.y, -q.pose.position.z});
        for (int y = 0; y < n; y++) for (int x = 0; x < n; x++) {
            XrVector3f d = rot(inv, {(x + .5f - n / 2.f) / n * wide, -(y + .5f - n / 2.f) / n * wide, -1}); // 53 degrees across
            float t = -e.z / d.z, u = (e.x + d.x * t) / q.size.width + .5f, v = .5f - (e.y + d.y * t) / q.size.height;
            if (t <= 0 || u < 0 || u >= 1 || v < 0 || v >= 1) continue;
            uint8_t* s = &px[((r.offset.y + (int)(v * r.extent.height)) * sw + r.offset.x + (int)(u * r.extent.width)) * 4], *p = &o[(y * n + x) * 4];
            for (int c = 0; c < 3; c++) p[c] = enc(lin(s[c]) + lin(p[c]) * (255 - s[3]) / 255.f); // blended as the headset does
            p[3] = (uint8_t)std::min(255, s[3] + p[3] * (255 - s[3]) / 255);
        }
    }
    return o;
}

// ---- performance probe ----
static std::vector<uint8_t> texels(4096 * 4096 * 2, 0x5a);
static ComPtr<ID3D11Texture2D> bcTexture(UINT n, bool data) { // BC3, all levels
    UINT mips = 1; while (n >> mips) mips++;
    D3D11_TEXTURE2D_DESC d{n, n, mips, 1, DXGI_FORMAT_BC3_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    std::vector<D3D11_SUBRESOURCE_DATA> s; for (UINT m = 0; m < mips; m++) s.push_back({texels.data(), std::max(1u, ((n >> m) + 3) / 4) * 16, 0});
    ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&d, data ? s.data() : nullptr, &t); return t;
}
// read-only, like DCS's own: every level filled with its own number
static ComPtr<ID3D11Texture2D> levels(UINT n, uint8_t first, D3D11_USAGE use = D3D11_USAGE_IMMUTABLE, UINT drop = 0, DXGI_FORMAT fmt = DXGI_FORMAT_BC7_UNORM) {
    UINT mips = 1; while (n >> mips) mips++; mips -= drop;
    D3D11_TEXTURE2D_DESC d{n, n, mips, 1, fmt, {1, 0}, use, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    std::vector<std::vector<uint8_t>> px(mips); std::vector<D3D11_SUBRESOURCE_DATA> s;
    for (UINT m = 0; m < mips; m++) { UINT w = std::max(1u, ((n >> m) + 3) / 4); px[m].assign(size_t(w) * w * 16, uint8_t(first + m)); s.push_back({px[m].data(), w * 16, 0}); }
    ComPtr<ID3D11Texture2D> t; dev->CreateTexture2D(&d, s.data(), &t); return t;
}
static UINT width(ID3D11Texture2D* t) { D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); return d.Width; }
static int firstByte(ID3D11Texture2D* t, UINT mip) {   // what level mip really holds
    D3D11_TEXTURE2D_DESC d; t->GetDesc(&d); d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> c; if (FAILED(dev->CreateTexture2D(&d, nullptr, &c))) return -1;
    ctx->CopyResource(c.Get(), t); D3D11_MAPPED_SUBRESOURCE m; if (FAILED(ctx->Map(c.Get(), mip, D3D11_MAP_READ, 0, &m))) return -1;
    int v = *(uint8_t*)m.pData; ctx->Unmap(c.Get(), mip); return v;
}
static uint64_t fill(uint8_t v) { uint64_t h = 14695981039346656037ull; for (int i = 0; i < 256 * 16; i++) h = (h ^ v) * 1099511628211ull; return h; } // a 64x64 level
static std::string slimLog() { FILE* f = _wfsopen(L"dist\\gazeradio.log", L"rb", _SH_DENYNO); std::string s; char b[4096]; size_t k; while (f && (k = fread(b, 1, sizeof b, f)) > 0) s.append(b, k); if (f) fclose(f); return s; }
static double makeTextures(int n) { // microseconds each
    LARGE_INTEGER a, b, f; QueryPerformanceFrequency(&f); bcTexture(256, true); QueryPerformanceCounter(&a);
    for (int i = 0; i < n; i++) bcTexture(256, true);
    QueryPerformanceCounter(&b); return (b.QuadPart - a.QuadPart) * 1e6 / f.QuadPart / n;
}
static std::vector<std::string> newest(const wchar_t* pattern) {
    WIN32_FIND_DATAW fd; std::wstring best; HANDLE h = FindFirstFileW((std::wstring(L"dist\\perf\\") + pattern).c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) { do if (best < fd.cFileName && (wcsstr(pattern, L"tex") || !wcsstr(fd.cFileName, L"tex"))) best = fd.cFileName; while (FindNextFileW(h, &fd)); FindClose(h); }
    std::vector<std::string> out; char b[2048]; FILE* f = _wfsopen((L"dist\\perf\\" + best).c_str(), L"r", _SH_DENYNO);
    if (f) { while (fgets(b, sizeof b, f)) out.push_back(b); fclose(f); } return out;
}
static std::string field(const std::vector<std::string>& c, size_t row, const char* name) {
    auto part = [](const std::string& s) { std::vector<std::string> v(1); for (char ch : s) if (ch == ',') v.push_back(""); else if (ch != '\n') v.back() += ch; return v; };
    auto h = part(c[0]), r = part(c[row]); if (h.size() != r.size()) return "columns differ";
    for (size_t i = 0; i < h.size(); i++) if (h[i] == name) return r[i]; return "no such column";
}
static void testSlim(XrInstance inst, XrSession ses, PFN_xrDestroySession ds, PFN_xrCreateSession cs, XrSessionCreateInfo& si, int level) {
    auto big = levels(4096, 10), mid = levels(2048, 30), cockpit = levels(4096, 100), small_ = levels(1024, 50);
    if (level == 0) { check("nothing halved without a list of what to keep", width(big.Get()) == 4096 && slimLog().find("SLIM off") != std::string::npos); ds(ses); printf("%d checks passed\n", checks); return; }
    check("4K texture halved", width(big.Get()) == 2048);
    check("its levels hold the right pictures", firstByte(big.Get(), 0) == 11 && firstByte(big.Get(), 11) == 22);
    check("2K texture follows the level", width(mid.Get()) == (level == 2 ? 1024u : 2048u));
    check("cockpit stays sharp", width(cockpit.Get()) == 4096 && firstByte(cockpit.Get(), 0) == 100);
    check("1K texture untouched", width(small_.Get()) == 1024);
    check("writable texture untouched", width(levels(4096, 10, D3D11_USAGE_DEFAULT).Get()) == 4096);
    check("incomplete texture untouched", width(levels(4096, 10, D3D11_USAGE_IMMUTABLE, 3).Get()) == 4096);
    check("typeless texture halved", width(levels(4096, 10, D3D11_USAGE_IMMUTABLE, 0, DXGI_FORMAT_BC7_TYPELESS).Get()) == 2048);
    struct { UINT top, n, wantTop, wantN; } v[] = {{0, 13, 0, 12}, {0, ~0u, 0, 12}, {0, 1, 0, 1}, {1, 1, 0, 1}, {1, 12, 0, 12}, {5, 3, 4, 3}, {12, 1, 11, 1}, {3, ~0u, 2, 10}};
    bool ok = true;
    for (auto& k : v) for (int arr = 0; arr < 2; arr++) {
        D3D11_SHADER_RESOURCE_VIEW_DESC d{DXGI_FORMAT_BC7_UNORM, arr ? D3D11_SRV_DIMENSION_TEXTURE2DARRAY : D3D11_SRV_DIMENSION_TEXTURE2D};
        if (arr) d.Texture2DArray = {k.top, k.n, 0, 1}; else d.Texture2D = {k.top, k.n};
        ComPtr<ID3D11ShaderResourceView> s; HRESULT r = dev->CreateShaderResourceView(big.Get(), &d, &s);
        if (r != S_OK) { printf("     view %u+%d refused\n", k.top, (int)k.n); ok = false; continue; }
        D3D11_SHADER_RESOURCE_VIEW_DESC g; s->GetDesc(&g); UINT t = arr ? g.Texture2DArray.MostDetailedMip : g.Texture2D.MostDetailedMip, n = arr ? g.Texture2DArray.MipLevels : g.Texture2D.MipLevels;
        if (t != k.wantTop || (n != k.wantN && n != ~0u)) { printf("     view %u+%d became %u+%d\n", k.top, (int)k.n, t, (int)n); ok = false; }
    }
    check("views move along with the missing level", ok);
    D3D11_SHADER_RESOURCE_VIEW_DESC d{DXGI_FORMAT_BC7_UNORM, D3D11_SRV_DIMENSION_TEXTURE2D}; d.Texture2D = {2, 3}; ComPtr<ID3D11ShaderResourceView> s; dev->CreateShaderResourceView(cockpit.Get(), &d, &s); s->GetDesc(&d);
    check("views of untouched textures stay", d.Texture2D.MostDetailedMip == 2 && d.Texture2D.MipLevels == 3);
    std::vector<std::thread> th; std::atomic<int> wrong{0};
    for (int i = 0; i < 6; i++) th.emplace_back([&, i] { for (int k = 0; k < 12; k++) if (width(levels(4096, uint8_t(i % 2 ? 100 : 10)).Get()) != (i % 2 ? 4096u : 2048u)) wrong++; });
    for (auto& t : th) t.join(); check("right with many threads loading", wrong == 0);
    frames(5); Sleep(2200);
    auto c = newest(L"perf-*.csv"); size_t r = c.size() - 1; printf("     %s", c[r].c_str());
    check("recording has the saving", field(c, r, "slim_saved_mb") != "columns differ" && atof(field(c, r, "slim_saved_mb").c_str()) >= (level == 2 ? 20 : 16) && atoi(field(c, r, "slim_live").c_str()) == (level == 2 ? 2 : 1));
    ds(ses); check("still halves after VR closes, as DCS keeps running", width(levels(4096, 10).Get()) == 2048);
    check("log sums it up", slimLog().find("SLIM halved") != std::string::npos);
    check("session again", XR_SUCCEEDED(cs(inst, &si, &ses))); check("still on", width(levels(4096, 10).Get()) == 2048); ds(ses);
    printf("%d checks passed\n", checks);
}
static void testPerf(XrNegotiateApiLayerRequest& rq, XrInstance inst, XrSession ses, PFN_xrDestroySession ds, PFN_xrCreateSession cs, XrSessionCreateInfo& si, HMODULE dll, double plainUs) {
    PFN_xrWaitFrame wf; rq.getInstanceProcAddr(inst, "xrWaitFrame", (PFN_xrVoidFunction*)&wf);
    auto big = bcTexture(2048, true), other = bcTexture(1024, false), tiny = bcTexture(64, true);
    ComPtr<ID3D11ShaderResourceView> v1, v2, v3; dev->CreateShaderResourceView(big.Get(), nullptr, &v1);
    D3D11_SHADER_RESOURCE_VIEW_DESC vd{DXGI_FORMAT_BC3_UNORM, D3D11_SRV_DIMENSION_TEXTURE2D}; vd.Texture2D = {0, 12}; dev->CreateShaderResourceView(big.Get(), &vd, &v2);
    vd.Texture2D = {2, 3}; dev->CreateShaderResourceView(big.Get(), &vd, &v3);
    check("textures and views still work", big && other && tiny && v1 && v2 && v3);
    D3D11_TEXTURE2D_DESC bad{0, 0, 1, 1, DXGI_FORMAT_BC3_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0}, fine{256, 256, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D11Texture2D> no;
    check("a texture that is only checked, not made, behaves as before", dev->CreateTexture2D(&fine, nullptr, nullptr) == S_FALSE);
    auto run = [&](int ms) { DWORD until = GetTickCount() + ms; while (GetTickCount() < until) { XrFrameWaitInfo wi{XR_TYPE_FRAME_WAIT_INFO}; XrFrameState st{XR_TYPE_FRAME_STATE}; wf(ses, &wi, &st); frames(1); } };
    run(4500);
    auto c = newest(L"perf-*.csv"), x = newest(L"*-textures.csv");
    check("a line a second", c.size() >= 4 && c.size() <= 6);
    size_t r = c.size() - 1; auto num = [&](const char* n) { return atof(field(c, r, n).c_str()); };
    printf("     %s     %s", c[0].c_str(), c[r].c_str());
    check("every line has every column", field(c, 1, "look") != "columns differ" && field(c, r, "look") != "columns differ");
    check("frame time and waiting are right", num("avg_ms") > 14 && num("avg_ms") < 40 && num("wait_ms") > 4 && num("wait_ms") < 25 && num("own_ms") < 2);
    check("memory is filled in", num("dcs_vram_mb") > 1 && num("dcs_vram_budget_mb") > 100 && num("ram_free_mb") > 100 && num("dcs_private_mb") > 1);
    auto line = [&](const char* s) { return std::count_if(x.begin(), x.end(), [&](const std::string& l) { return l.find(s) != std::string::npos; }); };
    check("big texture listed with its size and contents", line(",2048,2048,12,1,77,1,0,8,0,0,5592432,1,") == 1);
    check("texture without contents marked", line(",1024,1024,11,1,77,1,0,8,0,0,1398128,0,0000000000000000") == 1);
    check("small ones skipped", line(",64,64,") == 0);
    check("ways of asking for detail counted", num("views_all") >= 1 && num("views_full") == 1 && num("views_part") == 1);
    double live = num("tex_live"); v1.Reset(); v2.Reset(); v3.Reset(); big.Reset(); ctx->ClearState(); ctx->Flush(); run(1500);
    c = newest(L"perf-*.csv"); r = c.size() - 1; check("freed texture leaves the list", num("tex_live") == live - 1);
    double us = 1e9; for (int i = 0; i < 5; i++) us = std::min(us, makeTextures(2000)); printf("     creating a texture: %.1f us, with the probe %.1f us\n", plainUs, us);
    check("probe adds little to loading", us < plainUs + 15);
    std::vector<std::thread> th; for (int i = 0; i < 6; i++) th.emplace_back([] { for (int k = 0; k < 1500; k++) bcTexture(256, k % 2 == 0); });
    run(1500); for (auto& t : th) t.join(); ctx->Flush(); run(1500);
    c = newest(L"perf-*.csv"); r = c.size() - 1; check("nothing lost when many threads load", num("tex_live") == live - 1);
    ds(ses); auto after = bcTexture(512, true); check("textures work after VR closes", after != nullptr);
    Sleep(1100); check("session again", XR_SUCCEEDED(cs(inst, &si, &ses))); run(1500);
    c = newest(L"perf-*.csv"); check("records again after a restart of VR", c.size() >= 2);
    ds(ses); PFN_xrDestroyInstance di; rq.getInstanceProcAddr(inst, "xrDestroyInstance", (PFN_xrVoidFunction*)&di); di(inst);
    FreeLibrary(dll); other.Reset(); tiny.Reset(); after.Reset(); ctx->Flush(); auto late = bcTexture(256, true); late.Reset(); ctx->Flush();
    check("closing in DCS's order is safe", GetModuleHandleW(L"gazeradio.dll") != nullptr);
    if (ComPtr<ID3D11InfoQueue> iq; SUCCEEDED(dev.As(&iq))) check("no D3D warnings", iq->GetNumStoredMessages() == 0);
    printf("%d checks passed, longest xrEndFrame %.2f ms\n", checks, maxMs);
}

// ---- CDU ----
static SOCKET crx; static std::string cduPage = "CD1\t1";
static std::vector<std::string> cp; static std::string view;
static void cduFrames(int n, bool feed = true) {
    for (int i = 0; i < n; i++) {
        if (feed && i % 10 == 0) sendMenu(cduPage);
        frames(1);
        char b[128]; int k; while ((k = recv(crx, b, 127, 0)) > 0) { std::string m(b, k); if (m[1] == 'P' || m[1] == 'S' || m[1] == 'R') cp.push_back(m); else view = m; }
    }
}
// fingertip over panel pixel x,y, z metres in front; lead = how far the middle finger trails
static void finger(float x, float y, float z, float lead = 0.03f) {
    const float ppm = 1000 / 0.30f; float px = (x - 500) / ppm, py = (590 - y) / ppm;
    jTip = {px, py, -0.45f + z}; jMid = {px, py, -0.45f + z + lead}; jThumb = {px + 0.08f, py, -0.40f + z}; // panel straight ahead
}
static void poke(float x, float y, float lead = 0.03f) { finger(x, y, 0.05f, lead); cduFrames(6); finger(x, y, 0.02f, lead); cduFrames(3); finger(x, y, -0.01f, lead); cduFrames(6); }
static void pull(float x, float y) { finger(x, y, 0.05f); cduFrames(6); }
static void pinch(bool on) {
    jPalm.position = {0.02f, -0.05f, -0.35f}; jPalm.orientation = {-0.70710678f, 0, 0, 0.70710678f}; // palm side (-Y) turned to the head (+Z)
    jThumb = {0, 0, -0.35f}; jMid = {0, on ? 0.01f : 0.06f, -0.35f}; jTip = {0.03f, 0.05f, -0.35f};
}
static bool cduShown() { for (auto& q : quads) if (q.subImage.imageRect.extent.width == 1000) return true; return false; }

static void hold(XrVector3f at, bool on) { float g = on ? 0.006f : 0.025f; jTip = {at.x, at.y + g, at.z}; jThumb = {at.x, at.y - g, at.z}; jMid = {at.x, at.y - 0.04f, at.z + 0.05f}; jPalm = {{0,0,0,1}, {at.x, at.y - 0.08f, at.z + 0.08f}}; }
static float apart(XrVector3f a, XrVector3f b) { return sqrtf((a.x-b.x)*(a.x-b.x) + (a.y-b.y)*(a.y-b.y) + (a.z-b.z)*(a.z-b.z)); }
static void openClose() { pinch(false); cduFrames(5); pinch(true); cduFrames(65); pinch(false); cduFrames(5); }
static XrPosef dropped;
static void testMove() {
    const XrVector3f bar{0.02f, 0.168f, -0.435f};
    head = {{0,0,0,1},{0,0,0}}; openClose();
    XrPosef start = quads[0].pose; cp.clear();
    hold({0, 0, -0.42f}, false); cduFrames(3); hold({0, 0, -0.42f}, true); cduFrames(5); hold({0.1f, 0, -0.42f}, true); cduFrames(10);
    check("pinching away from the bar moves nothing", !memcmp(&start, &quads[0].pose, sizeof start));
    hold(bar, true); cduFrames(5); check("arriving already pinched does not grab", !memcmp(&start, &quads[0].pose, sizeof start));
    hold(bar, false); cduFrames(5); hold(bar, true); cduFrames(3);
    XrVector3f to{bar.x - 0.20f, bar.y - 0.10f, bar.z + 0.03f};
    for (int i = 1; i <= 20; i++) { hold({bar.x - 0.01f * i, bar.y - 0.005f * i, bar.z + 0.0015f * i}, true); cduFrames(1); }
    cduFrames(20);
    XrPosef p = quads[0].pose; XrVector3f held = rot(p.orientation, {0.02f, 0.168f, 0.015f});
    check("bar stays in the fingers", apart({p.position.x + held.x, p.position.y + held.y, p.position.z + held.z}, to) < 0.004f);
    XrVector3f n = rot(p.orientation, {0, 0, 1}); float d = apart(p.position, {0,0,0});
    check("panel keeps facing the head", -(n.x * p.position.x + n.y * p.position.y + n.z * p.position.z) / d > 0.999f);
    savePng(L"build\\cdu_drag.png", readback(quads[0].subImage.swapchain), 1000, 1180);
    handSeen = false; cduFrames(5); handSeen = true; cduFrames(5); check("a tracking blink keeps hold", apart(quads[0].pose.position, p.position) < 0.002f);
    hold(to, false); cduFrames(10); dropped = quads[0].pose;
    hold({0, -0.1f, -0.3f}, false); cduFrames(10);
    check("stays where it was let go", !memcmp(&dropped, &quads[0].pose, sizeof dropped) && apart(dropped.position, p.position) < 0.004f);
    check("moving pressed no keys", cp.empty());
    openClose(); check("closed", !cduShown());
    head = {{0, 0.0998334f, 0, 0.9950042f}, {0.03f, 0, 0}}; // look 11 degrees left
    openClose(); check("reopens in the same place wherever you look", cduShown() && apart(quads[0].pose.position, dropped.position) < 0.001f);
    openClose(); appAt.position = {0.05f, 0, 0}; openClose();
    check("follows a cockpit recentre", cduShown() && fabsf(quads[0].pose.position.x - dropped.position.x - 0.05f) < 0.001f);
    openClose(); appAt.position = {3, 0, 0}; openClose(); check("out of reach: opens in view", cduShown() && apart(quads[0].pose.position, head.position) < 0.46f);
    openClose(); appAt.position = {}; check("closed again", !cduShown());
}
static void testCdu(const wchar_t* png) {
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(47813);
    crx = socket(AF_INET, SOCK_DGRAM, 0); check("CDU port free", bind(crx, (sockaddr*)&a, sizeof a) == 0);
    u_long nb = 1; ioctlsocket(crx, FIONBIO, &nb);
    head = {{0,0,0,1},{0,0,0}};
    pinch(true); cduFrames(80, false); check("pinch does nothing outside the A-10C II", !cduShown());
    pinch(false); cduFrames(5);
    pinch(true); cduFrames(15); check("brief pinch does not open", !cduShown());
    cduFrames(60); check("held pinch opens the panel", cduShown() && view == "CV1 1");
    cduFrames(80); check("holding on does not toggle again", cduShown());
    pinch(false); cduFrames(10);
    cduPage = "CD1\t1\n NAV         0    D5/B1 \n                        \n\xE2\x86\x92" "ALIGN          BLENDED\xCF\x86\n                        \n\xE2\x86\x92TIME        ATTRIBUTES\xE2\x86\x90\n                        \n\xE2\x86\x92UPDATE         OPTIONS\xE2\x86\x90\n                        \n\xE2\x86\x92" "DTSUPLOAD       DIVERT\xE2\x86\x90\n[N41\xE2\x96\xA0           ]       ";
    cp.clear(); pull(200, 554); finger(200, 554, 0.02f); cduFrames(5); check("hover presses nothing", cp.empty() && quads.size() == 3);
    poke(200, 554); check("poke NAV sends its command", !cp.empty() && cp[0].find(" 3010 1 419 1") != std::string::npos);
    savePng(png, readback(quads[0].subImage.swapchain), 1000, 1180);
    size_t downs = cp.size(); cduFrames(30); check("held key repeats the same press", cp.size() > downs && cp.back() == cp[0]);
    pull(200, 554); check("pulling back releases", cp.back().find(" 3010 1 419 0") != std::string::npos);
    cp.clear(); poke(200, 554); pull(200, 554); poke(300, 654); pull(300, 654);
    std::string all; for (auto& m : cp) all += m + ";";
    check("two pokes, two different keys", all.find("3010 1 419 1") != std::string::npos && all.find("3017 1 427 1") != std::string::npos);
    cp.clear(); poke(200, 554, 0.002f); check("flat palm presses nothing", cp.empty()); pull(200, 554);
    finger(1100, 554, -0.02f); cduFrames(5); finger(800, 554, -0.02f); cduFrames(3); finger(400, 554, -0.02f); cduFrames(5);
    check("swiping in from the side presses nothing", cp.empty());
    pull(400, 554); poke(400, 554); handSeen = false; cduFrames(5); check("losing the hand releases the key", !cp.empty() && cp.back().back() == '0'); handSeen = true;
    // whole hand
    fullHand = true; finger(300, 654, 0.004f); cduFrames(4);
    check("hand shown once per eye, no dot", quads.size() == 3 && quads[1].eyeVisibility == XR_EYE_VISIBILITY_LEFT && quads[2].eyeVisibility == XR_EYE_VISIBILITY_RIGHT);
    for (int eye = 0; eye < 2; eye++) {
        auto keep = quads; quads = {keep[1 + eye]};
        auto im = eyeView(eye, 900); quads = keep;
        int top = -1, mx = 0, cnt = 0; // the fingertip is the highest point of this pose
        for (int y = 0; y < 900 && top < 0; y++) { cnt = 0; for (int x = 0; x < 900; x++) if (im[(y * 900 + x) * 4 + 3] > 128) { mx += x; cnt++; } if (cnt) { top = y; mx /= cnt; } }
        float z = -jTip.z, wx = (jTip.x - (eye ? 0.032f : -0.032f)) / z * 900 + 450, wy = -jTip.y / z * 900 + 450;
        printf("     eye %d fingertip drawn at %d,%d, tracked at %.0f,%.0f\n", eye, mx, top, wx, wy);
        check("drawn fingertip is where the finger is", abs(mx - (int)wx) <= 8 && abs(top - (int)wy) <= 14);
        savePng(eye ? L"build\\hand_right_eye.png" : L"build\\hand_left_eye.png", eyeView(eye, 900), 900, 900);
    }
    { XrVector3f was = jTip; auto keep = quads; bothHands = true; handPitch = 1.35f; jTip = {0.06f, 0.06f, -0.40f}; cduFrames(3); quads.erase(quads.begin()); savePng(L"build\\glove_back.png", eyeView(1, 1000), 1000, 1000);
      handTurn = 3.14159f; jTip = {-0.06f, 0.06f, -0.40f}; cduFrames(3); quads.erase(quads.begin()); savePng(L"build\\glove_palm.png", eyeView(1, 1000), 1000, 1000); handTurn = 0; handPitch = 0.5f; bothHands = false; jTip = was; cduFrames(3); }
    D3D11_VIEWPORT vp{1, 2, 3, 4, 0, 1}, back{}; UINT one = 1; ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST); D3D11_PRIMITIVE_TOPOLOGY topo;
    bothHands = true;
    D3D11_QUERY_DESC qd{D3D11_QUERY_TIMESTAMP_DISJOINT, 0}; ComPtr<ID3D11Query> dj, q0, q1; dev->CreateQuery(&qd, &dj); qd.Query = D3D11_QUERY_TIMESTAMP; dev->CreateQuery(&qd, &q0); dev->CreateQuery(&qd, &q1);
    ctx->Begin(dj.Get()); ctx->End(q0.Get()); cduFrames(1); ctx->End(q1.Get()); ctx->End(dj.Get());
    ctx->RSGetViewports(&one, &back); ctx->IAGetPrimitiveTopology(&topo);
    check("DCS drawing state untouched", !memcmp(&vp, &back, sizeof vp) && topo == D3D11_PRIMITIVE_TOPOLOGY_LINELIST);
    check("both hands drawn", quads.size() == 5);
    UINT64 a0, a1; D3D11_QUERY_DATA_TIMESTAMP_DISJOINT td{};
    while (ctx->GetData(dj.Get(), &td, sizeof td, 0) == S_FALSE) Sleep(1);
    while (ctx->GetData(q0.Get(), &a0, 8, 0) == S_FALSE) Sleep(1);
    while (ctx->GetData(q1.Get(), &a1, 8, 0) == S_FALSE) Sleep(1);
    printf("     GPU time with both hands: %.3f ms%s\n", (a1 - a0) * 1000.0 / td.Frequency, td.Disjoint ? " (unreliable)" : "");
    waitTimeouts = 2; cduFrames(1); check("busy runtime repeats the last hands", quads.size() == 5); waitTimeouts = 0;
    bothHands = false; cduFrames(2); check("one hand leaves", quads.size() == 3);
    handSeen = false; cduFrames(2); check("no hands, panel stays", quads.size() == 1); handSeen = true;
    fullHand = false; pull(400, 554);
    cp.clear(); pull(945, 30); poke(945, 30); check("X closes, sends no key", !cduShown() && cp.empty() && view == "CV1 0");
    pull(945, 30); pinch(false); cduFrames(5); pinch(true); cduFrames(65); check("pinch opens again", cduShown());
    pinch(false); cduFrames(5); pinch(true); cduFrames(65); check("pinch closes", !cduShown()); pinch(false); cduFrames(5);
    testMove();
}

// ---- touch alignment ----
static XrQuaternionf qm(XrQuaternionf a, XrQuaternionf b) { return {a.w*b.x+a.x*b.w+a.y*b.z-a.z*b.y, a.w*b.y-a.x*b.z+a.y*b.w+a.z*b.x, a.w*b.z+a.x*b.y-a.y*b.x+a.z*b.w, a.w*b.w-a.x*b.x-a.y*b.y-a.z*b.z}; }
static XrVector3f shift{0.02f, -0.05f, 0.03f}; static float wrongYaw = 0.07f; static bool camOn = true; // cockpit origin in LOCAL
static bool turning; static int lagTick; // attitude lags behind the camera, as in a turn: rotates about the aircraft origin, 4.3 m back and 1.28 m down
static std::string camPose(float yaw) { // camera in the model frame, seen with the heading off by yaw
    XrQuaternionf y{0, sinf(yaw / 2), 0, cosf(yaw / 2)}, q = qm(y, head.orientation);
    XrVector3f p = rot(y, {head.position.x - shift.x, head.position.y - shift.y, head.position.z - shift.z}), f = rot(q, {0,0,-1}), u = rot(q, {0,1,0});
    if (turning && lagTick++ % 6 < 4) { float a = (1 + lagTick % 3) * 0.006f * (lagTick % 2 ? 1 : -0.6f); XrQuaternionf L{sinf(a / 2) * 0.6f, 0, sinf(a / 2) * 0.8f, cosf(a / 2)}; XrVector3f o{0, -1.282f, 4.3f}, d = rot(L, {p.x - o.x, p.y - o.y, p.z - o.z}); p = {o.x + d.x, o.y + d.y, o.z + d.z}; f = rot(L, f); u = rot(L, u); }
    char b[200]; snprintf(b, sizeof b, "%.5f %.5f %.5f %.6f %.6f %.6f %.6f %.6f %.6f", p.x, p.y, p.z, f.x, f.y, f.z, u.x, u.y, u.z); return b;
}
static void touchFrames(int n) {
    for (int i = 0; i < n; i++) {
        if (camOn && i % 4 == 0) sendMenu("CM1\t" + camPose(0) + " " + camPose(wrongYaw) + " 0.00 54.0");
        cduFrames(1);
    }
}
static const wchar_t* g_logName = L"dist\\gazeradio.log";
static std::string logText() { FILE* f = _wfopen(g_logName, L"rb"); std::string s; char b[4096]; size_t k; while (f && (k = fread(b, 1, sizeof b, f)) > 0) s.append(b, k); if (f) fclose(f); return s; }
static bool labelOn() { for (auto& q : quads) if (q.subImage.imageRect.extent.height == 90) return true; return false; }
static int marksAt() { for (size_t i = 0; i < quads.size(); i++) if (quads[i].subImage.imageRect.extent.width == 1024) return (int)i; return -1; }
static const char* jetPoints;                           // the table in use, when not the A-10C II's or the Hornet's
static XrVector3f model(const char* name) { // position from the generated table
    FILE* f = fopen(jetPoints ? jetPoints : strncmp(name, "pnt_", 4) ? "layer/touch_points.inc" : "layer/touch_points_f18.inc", "rb"); char b[400]; XrVector3f v{}; std::string key = std::string("\"") + name + "\"";
    while (f && fgets(b, 400, f)) if (strstr(b, key.c_str())) { sscanf_s(strstr(b, "\", {") + 3, "{%ff, %ff, %ff", &v.x, &v.y, &v.z); break; }
    if (f) fclose(f);
    if (v.z > -0.2f) { printf("FAIL no position for %s\n", name); exit(1); }
    return v;
}
static void testTouch() {
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(47813);
    crx = socket(AF_INET, SOCK_DGRAM, 0); check("CDU port free", bind(crx, (sockaddr*)&a, sizeof a) == 0);
    u_long nb = 1; ioctlsocket(crx, FIONBIO, &nb);
    head = {{0,0,0,1},{0,0,0}}; fullHand = true; handSeen = false;
    cduFrames(30, false); check("nothing outside the A-10C II", quads.empty());
    camOn = false; touchFrames(30); check("says it waits for camera data, asks for it", labelOn() && marksAt() < 0 && view == "CT1 1");
    camOn = true; touchFrames(130); check("markers appear once aligned", marksAt() >= 0);
    check("uses grid heading", logText().find("align: offset 20.0 -50.0 30.0") != std::string::npos);
    // UFC 5 in the model: must be drawn where DCS (54 mm eyes) draws it, as seen by each real eye (64 mm)
    const XrVector3f ufc5 = model("PNT-BTN-UFC-5");
    XrVector3f p{ufc5.x + shift.x, ufc5.y + shift.y, ufc5.z + shift.z};
    auto err = [&](int eye) {
        int k = marksAt(); auto keep = quads; quads = {keep[k + eye]}; auto im = eyeView(eye, 1800); quads = keep;
        float ex = eye ? 0.027f : -0.027f, wx = (p.x - ex) / -p.z * 1800 + 900, wy = -p.y / -p.z * 1800 + 900, sx = 0, sy = 0, sw = 0;
        for (int y = (int)wy - 12; y <= wy + 12; y++) for (int x = (int)wx - 12; x <= wx + 12; x++) { float w = im[(y * 1800 + x) * 4 + 3]; sx += w * (x + .5f); sy += w * (y + .5f); sw += w; }
        if (sw < 1000) return 99.f;
        float dx = sx / sw - wx, dy = sy / sw - wy; printf("     eye %d marker off by %.2f %.2f px of 34 px per degree\n", eye, dx, dy); return sqrtf(dx * dx + dy * dy);
    };
    check("left eye marker is on the button", err(0) < 2.f); check("right eye marker is on the button", err(1) < 2.f);
    // where the eyes place that button: farther away by 64/54
    handSeen = true; float k = 64 / 54.f; jTip = {p.x * k + 0.004f, p.y * k - 0.003f, p.z * k + 0.01f};
    touchFrames(130);
    check("fingertip finds the control, with its name", labelOn() && quads.size() == 5);
    std::string l = logText(); size_t at = l.find("TOUCH rest right hand on PNT-BTN-UFC-5");
    check("resting on it notes the error", at != std::string::npos && l.find("right 4.0 up -3.0 back 10.0", at) != std::string::npos);
    for (int eye = 0; eye < 2; eye++) savePng(eye ? L"build\\touch_right_eye.png" : L"build\\touch_left_eye.png", eyeView(eye, 900), 900, 900);
    check("noted once", l.find("TOUCH rest", at + 5) == std::string::npos);
    bool pressed = false; for (auto& m : cp) pressed |= m[1] == 'P'; check("never sends a press", !pressed);
    handSeen = false; shift.x += 0.1f; touchFrames(200); check("learns again after a recentre", logText().find("offset 120.0 -50.0 30.0") != std::string::npos);
    closesocket(crx);
}

// ---- operating the cockpit ----
static const float K = 64 / 54.f; // eyes 64 mm apart, DCS draws for 54
// fingertip on the line to a control, at a share of where it looks to be; side = metres right
static void aim(const char* name, float share, float side = 0) {
    XrVector3f m = model(name), p{m.x + shift.x, m.y + shift.y, m.z + shift.z}; jTip = {p.x * K * share + side, p.y * K * share, p.z * K * share};
}
static void away() { handSeen = false; gesture = 0; touchFrames(8); handSeen = true; cp.clear(); }
static void go(const char* n, float from, float to, int f) { for (int i = 0; i <= f; i++) { aim(n, from + (to - from) * i / f); touchFrames(1); } }
static bool said(const std::string& kind, const std::string& tail) { for (auto& m : cp) if (m.rfind(kind + " ", 0) == 0 && m.size() >= tail.size() && m.compare(m.size() - tail.size(), tail.size(), tail) == 0) return true; return false; }
static int ids() { std::vector<std::string> v; for (auto& m : cp) { auto s = m.substr(4, m.find(' ', 4) - 4); if (std::find(v.begin(), v.end(), s) == v.end()) v.push_back(s); } return (int)v.size(); }
static bool endsWith(const std::string& s, const std::string& t) { return s.size() >= t.size() && !s.compare(s.size() - t.size(), t.size(), t); }
static XrVector3f about{0, 0, -1};
static void rollHand(float deg) { float a = deg * 3.14159265f / 360, s = sinf(a); jPalm.orientation = {about.x * s, about.y * s, about.z * s, cosf(a)}; } // clockwise as the pilot sees it
static void turnTo(float from, float to, int n) { for (int i = 1; i <= n; i++) { rollHand(from + (to - from) * i / n); touchFrames(1); } touchFrames(16); }
static void take(const char* n) { away(); rollHand(0); aim(n, 0.97f); touchFrames(8); gesture = 1; touchFrames(5); }
static int turned(const char* n) { // tenths of a degree in the last message about it
    for (size_t i = cp.size(); i-- > 0;) { char name[64]; unsigned id; int t; if (sscanf_s(cp[i].c_str(), "TR1 %u %63s %d", &id, name, 64, &t) == 3 && !strcmp(name, n)) return t; } return 99999;
}
// thumb tip at a control or beside it, index finger gap mm above
static void around(const char* n, float gap, float share = 1, float side = 0) { gesture = 4; gapMm = gap; aim(n, share, side); jTip.y += gap / 1000; }
static int bubbleBlue(int eye) { // strongest blue in one eye's picture, and nothing solid
    int best = 0; auto all = quads; quads.clear(); for (auto& q : all) if (q.subImage.imageRect.extent.width == 1024) quads.push_back(q); auto im = eyeView(eye, 900); quads = all; for (size_t i = 0; i < im.size(); i += 4) if (im[i + 3] > 20 && im[i] > im[i + 2] + 15) best = std::max(best, (int)im[i + 3]); return best;
}
static void testPress() {
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(47813);
    crx = socket(AF_INET, SOCK_DGRAM, 0); check("CDU port free", bind(crx, (sockaddr*)&a, sizeof a) == 0);
    u_long nb = 1; ioctlsocket(crx, FIONBIO, &nb);
    head = {{0,0,0,1},{0,0,0}}; fullHand = true; handSeen = false;
    touchFrames(130); check("clean cockpit without a hand near", quads.empty() && logText().find("TOUCH align") != std::string::npos);
    const char* B = "PNT-BTN-UFC-5";
    away(); aim(B, 0.6f); touchFrames(30); check("a hand away from the panel shows nothing", quads.empty() && cp.empty());
    aim(B, 0.80f); touchFrames(30); check("nor one 17 cm before a button", quads.empty());
    gesture = 3; touchFrames(90); gesture = 0; touchFrames(3); check("thumb and middle finger together no longer matter", quads.empty() && cp.empty());
    aim(B, 0.96f); touchFrames(3); check("a hand brushing past does not flash up", quads.empty()); aim(B, 0.80f); touchFrames(10);
    aim(B, 0.98f); touchFrames(25); check("reaching for a button brings the hand, a bubble and the name, no press", quads.size() == 5 && labelOn() && marksAt() >= 0 && cp.empty());
    aim(B, 0.92f); touchFrames(80); check("a little back the hand stays, without a bubble", quads.size() == 2);
    aim(B, 0.6f); touchFrames(80); check("pulled away it goes", quads.empty());
    aim(B, 0.87f); touchFrames(12); check("it comes early, about 10 cm before the button, without a bubble", quads.size() == 2 && !labelOn()); aim(B, 0.6f); touchFrames(80);
    aim(B, 0.98f); touchFrames(10);
    for (int eye = 0; eye < 2; eye++) savePng(eye ? L"build\\press_right_eye.png" : L"build\\press_left_eye.png", eyeView(eye, 900), 900, 900);
    { const char* K1 = "PNT-LEV-RWR-BRT"; away(); around(K1, 40); touchFrames(10); wide = 2; savePng(L"build\\press_pinch.png", eyeView(1, 1200), 1200, 1200); wide = 1; }
    away(); go(B, 0.85f, 1.02f, 14); check("pushing through presses the button", said("TP1", "PNT-BTN-UFC-5 1") && ids() == 1);
    touchFrames(40); check("held while the finger stays", ids() == 1 && !said("TP1", " 0"));
    go(B, 1.02f, 0.9f, 8); check("pulling back lets go", said("TP1", "PNT-BTN-UFC-5 0") && ids() == 1);
    go(B, 0.9f, 1.02f, 10); check("and can press again", ids() == 2);
    away(); aim(B, 0.86f); touchFrames(25); go(B, 0.86f, 0.91f, 5); touchFrames(2); check("a jab far from the panel does nothing", cp.empty());
    away(); aim(B, 0.955f); touchFrames(25); go(B, 0.955f, 0.985f, 5); touchFrames(2); check("a pause and a jab press short of the panel", said("TP1", "PNT-BTN-UFC-5 1") && ids() == 1);
    handSeen = false; touchFrames(4); check("losing the hand lets go", said("TP1", "PNT-BTN-UFC-5 0"));
    away(); for (int i = -30; i <= 30; i++) { aim(B, 1.01f, i * 0.004f); touchFrames(1); } check("sweeping along the panel presses nothing", cp.empty());
    away(); gesture = 2; go(B, 0.85f, 1.04f, 14); check("a fist presses nothing", cp.empty());
    { auto beside = [&](float mm) { away(); XrVector3f m = model(B); (void)m; for (int i = 0; i <= 14; i++) { aim(B, 0.85f + 0.17f * i / 14, mm / 1000 * K); touchFrames(1); } return !cp.empty() && said("TP1", "PNT-BTN-UFC-5 1"); };
      check("5 mm beside a button still presses it", beside(5)); check("9 mm beside does not", !beside(9)); check("nor 9 mm to the left", !beside(-9)); away(); for (int i = 0; i <= 14; i++) { aim("PNT-BTN-RWR-MWS", 0.85f + 0.17f * i / 14); jTip.x += 0.009f * K * 0.71f; jTip.y += 0.009f * K * 0.71f; touchFrames(1); } check("nothing pressed 9 mm off a button on its own", cp.empty()); check("a near miss is noted", logText().find("TOUCH miss") != std::string::npos); }
    away(); go(B, 0.45f, 0.65f, 20); touchFrames(20); check("too far from the panel does nothing", cp.empty() && !labelOn());
    for (auto n : {"PTR-FIRE-LENG-PULL", "PTR-FIRE-EXTING-DISCH", "PTR-EXT-STORES-JETT", "PNT-TMB-CMSP-JTSN", "PTR-CNP-JETTARM", "PTR-CANOPY-OPEN"}) {
        away(); go(n, 0.85f, 1.04f, 14); for (auto& m : cp) if (m.find(n) != std::string::npos) check(n, false);
        away(); aim(n, 0.95f); touchFrames(8); gesture = 1; touchFrames(4); jTip.y += 0.03f; touchFrames(6);
        for (auto& m : cp) if (m.find(n) != std::string::npos) check(n, false);
    }
    check("fire handles, jettison and canopy cannot be operated", true);
    const char* S = "PNT-TMB-AHCP-MARM";
    away(); go(S, 0.85f, 1.04f, 14); check("pushing does not move a switch", !said("TP1", " 1") || cp[0].find("MARM") == std::string::npos);
    away(); aim(S, 0.97f); touchFrames(8); gesture = 1; touchFrames(5);
    check("pinching takes the switch without moving it", !cp.empty() && endsWith(cp.back(), "PNT-TMB-AHCP-MARM 0 1") && ids() == 1);
    for (int i = 0; i < 10; i++) { jTip.y += 0.002f; touchFrames(1); } touchFrames(4);
    check("moving up goes one position up", endsWith(cp.back(), "PNT-TMB-AHCP-MARM 1 1"));
    for (int i = 0; i < 9; i++) { jTip.y += 0.002f; touchFrames(1); } touchFrames(4);
    check("farther goes two", endsWith(cp.back(), "PNT-TMB-AHCP-MARM 2 1"));
    gesture = 0; touchFrames(4); check("opening the hand lets go", endsWith(cp.back(), "PNT-TMB-AHCP-MARM 2 0") && ids() == 1);
    away(); gesture = 1; aim(S, 0.97f, 0.15f); touchFrames(8); go(S, 0.97f, 0.97f, 8); jTip.y += 0.03f; touchFrames(6); check("a hand already pinched takes nothing", cp.empty());
    away(); aim("PTR-EPP-BATTERY-PWR", 0.97f); touchFrames(8); gesture = 1; touchFrames(4); for (int i = 0; i < 8; i++) { jTip.z -= 0.002f; touchFrames(1); } touchFrames(4);
    check("electrical panel: pinch and push forward", !cp.empty() && endsWith(cp.back(), "PTR-EPP-BATTERY-PWR 1 1"));
    away(); aim(S, 1); touchFrames(10); check("an open hand marks no switch", marksAt() < 0);
    around(S, 45); touchFrames(10); check("fingers closing around it do", marksAt() >= 0 && labelOn() && cp.empty());
    { wide = 2; int l = bubbleBlue(0), r = bubbleBlue(1); wide = 1; printf("     bubble opacity up to %d and %d of 255\n", l, r); check("the bubble is blue and see-through", l > 40 && r > 40 && l < 230 && r < 230); }
    around(S, 28); touchFrames(5); check("nearly closed is enough", !cp.empty() && endsWith(cp.back(), "PNT-TMB-AHCP-MARM 0 1"));
    around(S, 39); touchFrames(5); check("loose tracking keeps hold", endsWith(cp.back(), " 1"));
    around(S, 46); touchFrames(5); check("opening lets go", endsWith(cp.back(), " 0"));
    { const char* R = "PNT-LEV-RWR-BRT"; away(); around(R, 40); touchFrames(10); around(R, 26); touchFrames(5); bool knob = !cp.empty(); for (auto& m : cp) knob &= m.find(R) != std::string::npos; check("the knob between the fingers wins over a button under one tip", knob); }
    away(); go("PNT-BTN-RWR-MWS", 0.85f, 1.02f, 14); check("that button still works when pointed at", said("TP1", "PNT-BTN-RWR-MWS 1"));
    away(); around(S, 45, 0.9f); touchFrames(8); check("no bubble 9 cm short", marksAt() < 0); around(S, 15, 0.9f); touchFrames(5); check("and nothing taken there", cp.empty());
    auto tookS = [&] { for (auto& m : cp) if (m.find(S) != std::string::npos) return true; return false; };
    away(); around(S, 45, 1, 0.016f); touchFrames(8); around(S, 15, 1, 0.016f); touchFrames(5); check("beside the fingers is not between them", !tookS());
    away(); around(S, 45); jTip.y -= 0.045f; touchFrames(8); gapMm = 25; touchFrames(5); check("a switch at the index finger, not the thumb, is left alone", !tookS());
    away(); around(S, 45); jTip.y += 0.035f; touchFrames(8); gapMm = 15; touchFrames(5); check("nor is below both", !tookS());
    const char* H = "PNT-LVR-HSI-HDG";
    away(); rollHand(0); go(H, 0.85f, 1.04f, 14); check("pushing does not turn a knob", cp.empty());
    take(H); check("pinching takes the knob without turning it", cp.size() > 0 && turned(H) == 0 && ids() == 1);
    turnTo(0, 2.5f, 10); check("a small wobble does not turn it", turned(H) == 0);
    turnTo(2.5f, 34, 90); { int t = turned(H); printf("     34 degrees slowly gave %.1f\n", t / 10.f); check("a slow twist to the right turns it right, about as far", t > 250 && t < 360); }
    { int t = turned(H); turnTo(34, 14, 60); int b = turned(H); check("and back", b < t - 160 && b > t - 240); }
    gesture = 0; touchFrames(4); check("opening the hand lets the knob go", endsWith(cp.back(), " 0 0") && ids() == 1);
    take(H); turnTo(0, 60, 14); { int t = turned(H); printf("     60 degrees quickly gave %.1f\n", t / 10.f); check("a quick twist goes farther", t > 900 && t < 1900); }
    take(H); turnTo(0, 40, 60); check("each grab counts from nothing", turned(H) < 450);
    about = {0, -0.66f, -0.751f}; take("PNT-LEV-CMSP-MODE"); turnTo(0, 20, 30); check("flat panel, hand reaching down at an angle", endsWith(cp.back(), "PNT-LEV-CMSP-MODE 1 1"));
    about = {0, -0.97f, -0.243f}; take("PNT-LEV-CMSP-MODE"); turnTo(0, 20, 30); check("selector: one position to the right", endsWith(cp.back(), "PNT-LEV-CMSP-MODE 1 1"));
    turnTo(20, 52, 30); check("then the next", endsWith(cp.back(), "PNT-LEV-CMSP-MODE 2 1"));
    about = {0, 0, -1}; take("PNT-LVR-MFD-L"); turnTo(0, 20, 30); check("day/night selector is numbered the other way", endsWith(cp.back(), "PNT-LVR-MFD-L -1 1"));
    const char* C = "PNT-LVR-SAI-CAGE"; XrVector3f held;
    take(C); check("standby attitude knob starts pushed in", endsWith(cp.back(), " 0 1 0")); held = jTip;
    jTip = {held.x * 0.955f, held.y * 0.955f, held.z * 0.955f}; touchFrames(6); check("pulling the hand back pulls it", endsWith(cp.back(), " 1 1"));
    turnTo(0, 30, 40); check("twists while pulled", turned(C) > 200 && endsWith(cp.back(), " 1 1")); jTip = held; touchFrames(6); check("pushing it back in", endsWith(cp.back(), " 1 0"));
    rollHand(0); take("PTR-EPP-BATTERY-PWR"); for (int i = 0; i < 8; i++) { jTip.z -= 0.002f; touchFrames(1); } touchFrames(4);
    sendMenu("CD1\t0"); { auto keep = cduPage; cduPage = "CD1\t0"; bool c = camOn; camOn = false; touchFrames(12); check("leaving the aircraft lets go", endsWith(cp.back(), "PTR-EPP-BATTERY-PWR 1 0") && quads.empty()); cduPage = keep; camOn = c; }
    away(); go(B, 0.85f, 1.02f, 14); check("works again afterwards", said("TP1", "PNT-BTN-UFC-5 1"));
    away(); aim(B, 0.6f); jPalm.orientation = {-0.70710678f, 0, 0, 0.70710678f}; gesture = 3; touchFrames(90);
    check("palm towards you, that pinch still opens the CDU", cduShown());
    gesture = 0; touchFrames(10); gesture = 3; touchFrames(90); gesture = 0; rollHand(0); touchFrames(10); check("and closes it", !cduShown());
    turning = true; away(); touchFrames(150); check("a turn alone does not lose the place", logText().find("alignment changed") == std::string::npos);
    go(B, 0.85f, 1.02f, 14); check("presses in a turn", said("TP1", "PNT-BTN-UFC-5 1"));
    away(); shift = {shift.x - 0.12f, shift.y + 0.06f, shift.z + 0.05f}; touchFrames(60); handSeen = true; aim(B, 0.95f);
    { int k = 0; while (logText().find("learned the new place") == std::string::npos && k < 400) { touchFrames(10); k += 10; } printf("     relearned after %d more frames\n", k); check("relearns while turning", k < 400); }
    away(); go(B, 0.85f, 1.02f, 14); check("and presses the right button at the new place", said("TP1", "PNT-BTN-UFC-5 1") && ids() == 1);
    turning = false;
    away(); shift.y -= 0.05f; touchFrames(34); { bool say = labelOn() && marksAt() < 0; check("says it is lining up, shows no stale markers", say); } touchFrames(150);
    away(); appAt.position = {0.3f, 0, 0}; shift.x += 0.3f; touchFrames(3); cp.clear(); go(B, 0.85f, 1.02f, 14); check("follows at once when DCS moves its own space", said("TP1", "PNT-BTN-UFC-5 1") && ids() == 1 && logText().find("following") != std::string::npos);
    shift.x -= 0.3f; appAt.position = {}; away(); touchFrames(30);
    away(); shift.x += 0.1f; touchFrames(16); cp.clear(); go(B, 0.85f, 1.02f, 6); touchFrames(6); check("no press until relearned after a recentre", cp.empty());
    away(); touchFrames(150); go(B, 0.85f, 1.02f, 14); check("presses at the new place", said("TP1", "PNT-BTN-UFC-5 1"));
    away(); closesocket(crx);
}

struct Jet { const wchar_t* mode; const char *id, *name, *points, *button, *swtch, *knob; XrVector3f axis; float dy, dz; int least; };
static const Jet jets[] = {
    {L"viper", "CD1\t3", "F-16C", "layer/touch_points_f16.inc", "PTR-ICP-BTN-NMB5-176", "PTR-CLCP-TMB-MASTER-105", "PTR-HMDP-LVR-SMBINT-392", {-0.13f, -0.67f, -0.73f}, 0.002f, 0, 80},
    {L"thunder", "CD1\t4", "JF-17", "layer/touch_points_jf17.inc", "PNT_712", "PNT_509", "PNT_729", {0, 0.27f, -0.96f}, 0.0016f, -0.0012f, 130},
};
static const Jet* jetOn;
static std::vector<std::string> controls(const char* kinds) {
    std::vector<std::string> v; char b[400]; FILE* f = fopen(jetOn->points, "rb");
    while (f && fgets(b, 400, f)) { const char* k = strstr(b, "}, '"); char* q = strchr(b, '"'); if (k && q && strchr(kinds, k[4])) v.push_back(std::string(q + 1, strchr(q + 1, '"') - q - 1)); }
    if (f) fclose(f); return v;
}
static void testJet() {
    const Jet& J = *jetOn; jetPoints = J.points;
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(47813);
    crx = socket(AF_INET, SOCK_DGRAM, 0); check("CDU port free", bind(crx, (sockaddr*)&a, sizeof a) == 0);
    u_long nb = 1; ioctlsocket(crx, FIONBIO, &nb);
    head = {{0,0,0,1},{0,0,0}}; fullHand = true; handSeen = false; cduPage = J.id; std::string B = J.button, S = J.swtch, K = J.knob;
    touchFrames(130); check("lines up", quads.empty() && logText().find(std::string("TOUCH in the ") + J.name) != std::string::npos && logText().find("TOUCH align") != std::string::npos);
    away(); aim(J.button, 0.98f); touchFrames(25); check("hand, bubble and name on a button", labelOn() && marksAt() >= 0 && cp.empty());
    away(); go(J.button, 0.85f, 1.02f, 14); check("pushes it", said("TP1", B + " 1") && ids() == 1); go(J.button, 1.02f, 0.9f, 8); check("and lets go", said("TP1", B + " 0"));
    int wrong = 0, tried = 0;
    for (auto& n : controls("B")) { away(); aim(n.c_str(), 1); handPitch = 0.5f + atan2f(jTip.y, -jTip.z); go(n.c_str(), 0.85f, 1.02f, 14); tried++; if (!said("TP1", n + " 1") || ids() != 1) { wrong++; printf("     %s not pressed alone:", n.c_str()); for (auto& m : cp) printf(" [%s]", m.c_str()); printf("\n"); } } handPitch = 0.5f;
    printf("     %d buttons tried\n", tried); check("every button presses itself only", tried >= J.least && wrong == 0);
    int locked = 0;
    for (auto& n : controls("XR")) {
        locked++; away(); go(n.c_str(), 0.85f, 1.04f, 14); away(); around(n.c_str(), 45); touchFrames(8); around(n.c_str(), 25); touchFrames(6);
        for (auto& m : cp) if (m.find(n + " ") != std::string::npos) check(n.c_str(), false);
    }
    printf("     %d locked controls tried\n", locked); check("locked controls cannot be operated", locked >= 8);
    away(); aim(J.swtch, 0.97f); touchFrames(8); gesture = 1; touchFrames(5); check("pinches master arm", !cp.empty() && cp.back().find(S + " ") != std::string::npos);
    cp.clear(); for (int i = 0; i < 8; i++) { jTip.y += J.dy; jTip.z += J.dz; touchFrames(1); } touchFrames(4); check("and moves it up", !cp.empty() && endsWith(cp.back(), S + " 1 1"));
    about = J.axis; take(J.knob); turnTo(0, 30, 40); int t = turned(J.knob); printf("     turned %.1f degrees for 30\n", t / 10.f); check("a knob turns", t > 200 && t < 400); about = {0, 0, -1};
    // over to the A-10C II with its CDU, and back
    rollHand(0); away(); jetPoints = nullptr; cduPage = "CD1\t1"; shift = {-0.10f, 0.04f, -0.06f}; touchFrames(150); go("PNT-BTN-UFC-5", 0.85f, 1.02f, 14); check("the A-10C II works after it", said("TP1", "PNT-BTN-UFC-5 1") && ids() == 1);
    away(); jTip = {0, -0.1f, -0.5f}; jPalm.orientation = {-0.70710678f, 0, 0, 0.70710678f}; touchFrames(5); gesture = 3; touchFrames(90); gesture = 0; rollHand(0); touchFrames(10); check("its CDU opens", cduShown());
    jetPoints = J.points; cduPage = J.id; shift = {0.02f, -0.05f, 0.03f}; touchFrames(20); check("and closes in this aircraft", !cduShown());
    away(); closesocket(crx);
}
static void testHornet() {
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK); a.sin_port = htons(47813);
    crx = socket(AF_INET, SOCK_DGRAM, 0); check("CDU port free", bind(crx, (sockaddr*)&a, sizeof a) == 0);
    u_long nb = 1; ioctlsocket(crx, FIONBIO, &nb);
    head = {{0,0,0,1},{0,0,0}}; fullHand = true; handSeen = false; cduPage = "CD1\t2";
    touchFrames(130); check("lines up in the Hornet", quads.empty() && logText().find("TOUCH in the F/A-18C") != std::string::npos && logText().find("TOUCH align") != std::string::npos);
    const char* B = "pnt_115";
    away(); jTip = {0, -0.1f, -0.5f}; touchFrames(30); check("a hand in the open shows nothing", quads.empty() && cp.empty());
    away(); aim(B, 0.98f); touchFrames(20); check("bubble and name on UFC 5", labelOn() && marksAt() >= 0 && cp.empty());
    for (int eye = 0; eye < 2; eye++) savePng(eye ? L"build\\hornet_right_eye.png" : L"build\\hornet_left_eye.png", eyeView(eye, 900), 900, 900);
    away(); go(B, 0.85f, 1.02f, 14); check("pushes it", said("TP1", "pnt_115 1") && ids() == 1); go(B, 1.02f, 0.9f, 8); check("and lets go", said("TP1", "pnt_115 0"));
    int wrong = 0, tried = 0;                          // every button must be reachable on its own
    { FILE* f = fopen("layer/touch_points_f18.inc", "rb"); char b[400]; std::vector<std::string> names; while (f && fgets(b, 400, f)) if (strstr(b, "'B'")) { char* q = strchr(b, '"') + 1; names.push_back(std::string(q, strchr(q, '"') - q)); } if (f) fclose(f);
      for (auto& n : names) { away(); aim(n.c_str(), 1); handPitch = 0.5f + atan2f(jTip.y, -jTip.z); go(n.c_str(), 0.85f, 1.02f, 14); tried++; if (!said("TP1", n + " 1") || ids() != 1) { wrong++; printf("     %s not pressed alone\n", n.c_str()); } } handPitch = 0.5f; }
    printf("     %d buttons tried\n", tried); check("every Hornet button presses itself only", tried > 100 && wrong == 0);
    for (auto n : {"pnt_11", "pnt_27", "pnt_46", "pnt_50", "pnt_153", "pnt_235", "pnt_236", "pnt_258", "pnt_515", "pnt_42", "pnt_43", "pnt_229", "pnt_138", "pnt_295", "pnt_240"}) {
        away(); go(n, 0.85f, 1.04f, 14); away(); around(n, 45); touchFrames(8); around(n, 25); touchFrames(6);
        for (auto& m : cp) if (m.find(std::string(n) + " ") != std::string::npos) check(n, false);
    }
    check("fire, jettison, canopy, spin recovery, brake and wing fold cannot be operated", true);
    const char* S = "pnt_49"; away(); aim(S, 0.97f); touchFrames(8); gesture = 1; touchFrames(5);
    check("pinches master arm", !cp.empty() && endsWith(cp.back(), "pnt_49 0 1"));
    for (int i = 0; i < 8; i++) { jTip.y += 0.002f; touchFrames(1); } touchFrames(4); check("and moves it up", endsWith(cp.back(), "pnt_49 1 1"));
    away(); aim("pnt_404", 0.97f); touchFrames(8); gesture = 1; touchFrames(4); for (int i = 0; i < 8; i++) { jTip.z -= 0.002f; touchFrames(1); } touchFrames(4);
    check("battery: pinch and push forward", !cp.empty() && endsWith(cp.back(), "pnt_404 1 1"));
    take("pnt_124"); turnTo(0, 30, 40); check("channel knob turns", turned("pnt_124") > 200);
    rollHand(0); away(); jTip = {0, -0.1f, -0.5f}; jPalm.orientation = {-0.70710678f, 0, 0, 0.70710678f}; touchFrames(5); gesture = 3; touchFrames(90); gesture = 0; touchFrames(3);
    check("palm towards you: no CDU here, nothing happens", !cduShown() && quads.empty());
    rollHand(0); aim(B, 0.98f); touchFrames(25); check("and the hand comes when reaching", quads.size() >= 2);
    // over to the A-10C II, whose cockpit sits elsewhere, with its CDU, and back
    away(); cduPage = "CD1\t1"; shift = {-0.10f, 0.04f, -0.06f}; touchFrames(150); check("the A-10C II is learned afresh", logText().find("TOUCH in the A-10C II") != std::string::npos && logText().find("offset -100.0 40.0 -60.0") != std::string::npos);
    away(); go("PNT-BTN-UFC-5", 0.85f, 1.02f, 14); check("its own buttons work", said("TP1", "PNT-BTN-UFC-5 1") && ids() == 1);
    away(); jTip = {0, -0.1f, -0.5f}; jPalm.orientation = {-0.70710678f, 0, 0, 0.70710678f}; touchFrames(5); gesture = 3; touchFrames(90); gesture = 0; rollHand(0); touchFrames(10); check("its CDU opens", cduShown());
    cduPage = "CD1\t2"; shift = {0.02f, -0.05f, 0.03f}; touchFrames(20); check("the CDU closes in the Hornet", !cduShown());
    handSeen = false; touchFrames(150); away(); go(B, 0.85f, 1.02f, 14); check("and the Hornet's buttons work again", said("TP1", "pnt_115 1") && ids() == 1);
    away(); closesocket(crx);
}

// ---- HUD lines: DCS's own compiled shaders, taken from its cache into build/ils ----
static std::vector<char> blob(int n) { char p[64]; sprintf_s(p, "build/ils/%d.dxbc", n); FILE* f = fopen(p, "rb"); std::vector<char> b(200000); b.resize(f ? fread(b.data(), 1, b.size(), f) : 0); if (f) fclose(f); return b; }
static ComPtr<ID3D11PixelShader> pixel(int n, ID3D11ClassLinkage* link = nullptr) { auto b = blob(n); ComPtr<ID3D11PixelShader> s; if (b.empty() || FAILED(dev->CreatePixelShader(b.data(), b.size(), link, &s))) { printf("     shader %d missing\n", n); exit(1); } return s; }
struct Px { float r, g, b, a; };
static ComPtr<ID3D11GeometryShader> shape(ID3D11ClassLinkage* link = nullptr) { auto b = blob(12); ComPtr<ID3D11GeometryShader> s; if (b.empty() || FAILED(dev->CreateGeometryShader(b.data(), b.size(), link, &s))) { printf("     shape missing\n"); exit(1); } return s; }
// draws one line (or, without a shape shader, an area) the way DCS does; W x H pixels over 2 x 2 units
static std::vector<Px> draw(ID3D11GeometryShader* gs, ID3D11PixelShader* ps, Px color, UINT w, UINT h, float angle = 0, float y = 0, float width = 0.2f, float soft = 0.125f) {
    static ComPtr<ID3D11VertexShader> vs[2]; static ComPtr<ID3D11RasterizerState> rs;
    if (!vs[0]) for (int i = 0; i < 2; i++) {
        const char* src = i ? "cbuffer L : register(b0) { float4 e[2]; }; float4 main(uint i : SV_VertexID) : POSITION0 { return e[i]; }"
                            : "float4 main(uint i : SV_VertexID) : SV_POSITION { return float4(float2(i & 1, i >> 1) * 2 - 1, 0, 1); }";
        ComPtr<ID3DBlob> b; D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &b, nullptr); dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs[i]);
        CD3D11_RASTERIZER_DESC rd(D3D11_DEFAULT); rd.CullMode = D3D11_CULL_NONE; dev->CreateRasterizerState(&rd, &rs);
    }
    auto buf = [](const void* d, UINT n) { CD3D11_BUFFER_DESC bd(n, D3D11_BIND_CONSTANT_BUFFER); D3D11_SUBRESOURCE_DATA in{d, 0, 0}; ComPtr<ID3D11Buffer> b; dev->CreateBuffer(&bd, &in, &b); return b; };
    float g[128]{}, v[512]{}, c = cosf(angle) * 0.5f, s = sinf(angle) * 0.5f, e[8] = {-c, y - s, 0.5f, 1, c, y + s, 0.5f, 1};
    memcpy(g + 64, &color, 16); g[68] = 1; g[69] = width; g[70] = soft; // BlendColor at 256, Power at 272, lineParams at 276
    for (int i = 0; i < 4; i++) v[48 + i * 5] = v[64 + i * 5] = 1;      // gViewInv at 192, gProj at 256
    auto cb = buf(g, sizeof g), pv = buf(v, sizeof v), ends = buf(e, sizeof e);
    CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_R32G32B32A32_FLOAT, w, h, 1, 1, D3D11_BIND_RENDER_TARGET); ComPtr<ID3D11Texture2D> t, r; dev->CreateTexture2D(&td, nullptr, &t);
    ComPtr<ID3D11RenderTargetView> rtv; dev->CreateRenderTargetView(t.Get(), nullptr, &rtv);
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1}; ctx->ClearState(); float none[4]{}; ctx->ClearRenderTargetView(rtv.Get(), none);
    ctx->RSSetViewports(1, &vp); ctx->RSSetState(rs.Get()); ctx->OMSetRenderTargets(1, rtv.GetAddressOf(), nullptr); ctx->VSSetShader(vs[!!gs].Get(), nullptr, 0); ctx->PSSetShader(ps, nullptr, 0); ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf());
    if (gs) { ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_LINELIST); ctx->VSSetConstantBuffers(0, 1, ends.GetAddressOf()); ctx->GSSetShader(gs, nullptr, 0); ctx->GSSetConstantBuffers(0, 1, cb.GetAddressOf()); ctx->GSSetConstantBuffers(7, 1, pv.GetAddressOf()); ctx->Draw(2, 0); }
    else { ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP); ctx->Draw(4, 0); }
    td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; dev->CreateTexture2D(&td, nullptr, &r); ctx->CopyResource(r.Get(), t.Get());
    D3D11_MAPPED_SUBRESOURCE m; ctx->Map(r.Get(), 0, D3D11_MAP_READ, 0, &m); std::vector<Px> o(w * h); for (UINT i = 0; i < h; i++) memcpy(&o[i * w], (char*)m.pData + i * m.RowPitch, w * sizeof(Px)); ctx->Unmap(r.Get(), 0); ctx->ClearState(); return o;
}
static float apartBy(const std::vector<Px>& a, const std::vector<Px>& b) { float d = 0; for (size_t i = 0; i < a.size(); i++) d = std::max({d, fabsf(a[i].r - b[i].r), fabsf(a[i].g - b[i].g), fabsf(a[i].b - b[i].b), fabsf(a[i].a - b[i].a)}); return d; }
static float across(const std::vector<Px>& v, UINT w, UINT h) { float s = 0; for (UINT i = 0; i < h; i++) s += v[i * w + w / 2].a; return s * 2 / h; } // width of the line in its middle, in units
static float peak(const std::vector<Px>& v, UINT w, UINT h) { float s = 0; for (UINT i = 0; i < h; i++) s = std::max(s, v[i * w + w / 2].a); return s; }
static ComPtr<ID3D11PixelShader> dcsLine, dcsFlat; static ComPtr<ID3D11GeometryShader> dcsShape; // made before the layer is there
static void testHud(int width) {
    const Px hud{1 / 255.f, 1, 2 / 255.f, 1}, hudLinear{5e-6f, 1, 2.3e-5f, 1}, pure{0, 1, 0, 1}, mdi{30 / 255.f, 140 / 255.f, 0, 1}, white{1, 1, 1, 0.5f}, dim{0.2f / 255, 0.2f, 0.4f / 255, 0.3f};
    ComPtr<ID3D11ClassLinkage> link; dev->CreateClassLinkage(&link); // DCS's effects library passes one with every shader
    auto line = pixel(13, link.Get()), flat = pixel(10, link.Get()); auto gs = shape(link.Get());
    if (width == 0) { check("switched off: DCS's shaders stay", logText().find("HUD") == std::string::npos && apartBy(draw(gs.Get(), line.Get(), hud, 200, 200), draw(dcsShape.Get(), dcsLine.Get(), hud, 200, 200)) == 0); return; }
    std::string s = logText();
    check("all three shaders recognised", s.find("HUD line shader replaced") != std::string::npos && s.find("HUD area shader replaced") != std::string::npos && s.find("HUD line shape replaced") != std::string::npos);
    for (int i : {8, 16}) pixel(i);              // 2 to 7 are the A-10C's, see testHog
    check("the menus' and the displays' shaders are left alone", logText() == s);
    for (Px c : {pure, mdi, white}) for (float a : {0.f, 0.7f, 2.f}) {
        float d = apartBy(draw(gs.Get(), line.Get(), c, 200, 200, a), draw(dcsShape.Get(), dcsLine.Get(), c, 200, 200, a)); if (d > 1e-3f) printf("     apart by %.5f\n", d);
        check("other colours look exactly as before", d < 1e-3f && apartBy(draw(nullptr, flat.Get(), c, 8, 8), draw(nullptr, dcsFlat.Get(), c, 8, 8)) == 0);
    }
    auto lin = [](float v) { v /= 255; return powf((v + 0.055f) / 1.055f, 2.4f); }; const float R = lin(60), Gr = lin(245), B = lin(180);
    for (Px c : {hud, hudLinear, dim}) {
        auto a = draw(gs.Get(), line.Get(), c, 200, 200), b = draw(dcsShape.Get(), dcsLine.Get(), c, 200, 200); Px m = a[100 * 200 + 100], o = b[100 * 200 + 100];
        check("HUD green becomes the chosen colour", fabsf(m.r / o.g - R) < 0.003f && fabsf(m.g / o.g - Gr) < 0.003f && fabsf(m.b / o.g - B) < 0.003f && fabsf(m.a - o.a) < 0.01f);
        float q = (across(a, 200, 200) / c.a) / (across(b, 200, 200) / c.a); printf("     width %.3f of DCS's\n", q); check("and the chosen width", fabsf(q - width / 100.f) < 0.02f);
    }
    { auto a = draw(gs.Get(), line.Get(), hud, 300, 300, 0, 0, 0.18f, 0.15f), b = draw(dcsShape.Get(), dcsLine.Get(), hud, 300, 300, 0, 0, 0.18f, 0.15f); check("also with the helmet's proportions", fabsf(across(a, 300, 300) / across(b, 300, 300) - width / 100.f) < 0.02f); }
    // a line about as wide as a pixel, moved down in small steps: it must not flicker or vanish
    float lo = 9, hi = 0, weak = 9, dlo = 9, dhi = 0;
    for (int i = 0; i < 20; i++) {
        auto a = draw(gs.Get(), line.Get(), hud, 21, 21, 0, i / 20.f * 2 / 21, 0.06f, 0.0375f), b = draw(dcsShape.Get(), dcsLine.Get(), hud, 21, 21, 0, i / 20.f * 2 / 21, 0.06f, 0.0375f);
        float q = across(a, 21, 21), d = across(b, 21, 21); lo = std::min(lo, q); hi = std::max(hi, q); dlo = std::min(dlo, d); dhi = std::max(dhi, d); weak = std::min(weak, peak(a, 21, 21));
    }
    printf("     pixel-thin line: light varies %.0f%% (DCS's own %.0f%%), weakest peak %.2f\n", (hi - lo) / hi * 100, (dhi - dlo) / dhi * 100, weak);
    check("a line thinner than a pixel stays steady and visible", (hi - lo) / hi < 0.05f && weak > 0.25f);
    check("areas change colour too", fabsf(draw(nullptr, flat.Get(), hud, 8, 8)[9].b - B) < 0.003f);
    static std::vector<Px> pic; if (width < 50) for (auto* g : {dcsShape.Get(), gs.Get()}) { auto a = draw(g, g == gs.Get() ? line.Get() : dcsLine.Get(), hud, 200, 200, 0.5f); pic.insert(pic.end(), a.begin(), a.end()); }
    if (!pic.empty()) { FILE* f = fopen("build/hudline.raw", "wb"); fwrite(pic.data(), 16, pic.size(), f); fclose(f); }
}

// ---- the A-10C's HUD and helmet: DCS's own pictures (copied to build/hog) and shaders ----
static const char* const kHog[] = {"font_HUD_A10", "font_HMCS_A10", "Indication_hud_A-10C", "Indication_HMCS_A-10C", "Lines_hud_A-10C"};
static ComPtr<ID3D11ShaderResourceView> hogTex(int n, bool other = false) { // the way DCS makes them; other = one pixel differs, so another picture
    char p[64]; sprintf_s(p, "build/hog/%s.tga", kHog[n]); std::vector<uint8_t> f(5000000); FILE* in = fopen(p, "rb"); f.resize(in ? fread(f.data(), 1, f.size(), in) : 0); if (in) fclose(in); if (f.empty()) { printf("     %s missing\n", p); exit(1); }
    int w = f[12] | f[13] << 8, h = f[14] | f[15] << 8, k = 0; std::vector<std::vector<uint8_t>> px; std::vector<D3D11_SUBRESOURCE_DATA> d; while (std::max(w, h) >> k) k++;
    if (other) for (int i = 0; i < 64; i++) for (int j = 0; j < 8; j++) f[18 + (j * w + i) * 4 + 3] = 255;
    for (int m = 0; m < k; m++) {
        int mw = std::max(1, w >> m), mh = std::max(1, h >> m); px.emplace_back(size_t(mw) * mh * 4, (uint8_t)255);
        for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
            int x0 = x * w / mw, x1 = (x + 1) * w / mw, y0 = y * h / mh, y1 = (y + 1) * h / mh, s = 0;
            for (int yy = y0; yy < y1; yy++) for (int xx = x0; xx < x1; xx++) s += f[18 + (size_t(h - 1 - yy) * w + xx) * 4 + 3];
            px[m][(size_t(y) * mw + x) * 4 + 3] = (uint8_t)(float(s) / ((x1 - x0) * (y1 - y0)) + 0.5f);
        }
    }
    for (int m = 0; m < k; m++) d.push_back({px[m].data(), UINT(std::max(1, w >> m) * 4), 0});
    D3D11_TEXTURE2D_DESC td{(UINT)w, (UINT)h, (UINT)k, 1, DXGI_FORMAT_R8G8B8A8_UNORM, {1, 0}, D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, 0};
    ComPtr<ID3D11Texture2D> t; ComPtr<ID3D11ShaderResourceView> v; dev->CreateTexture2D(&td, d.data(), &t); dev->CreateShaderResourceView(t.Get(), nullptr, &v); return v;
}
static std::vector<Px> show(ID3D11PixelShader* ps, ID3D11ShaderResourceView* v, Px color, UINT w, UINT h, float power = 1, std::vector<Px>* mask = nullptr) {
    static ComPtr<ID3D11VertexShader> vs; static ComPtr<ID3D11SamplerState> ss; static ComPtr<ID3D11RasterizerState> rs;
    if (!vs) {
        const char* src = "void main(uint i : SV_VertexID, out float4 p : SV_POSITION, out float3 u : TEXCOORD0) { u = float3(i & 1, i >> 1, 0); p = float4(u.x * 2 - 1, 1 - u.y * 2, 0, 1); }";
        ComPtr<ID3DBlob> b; D3DCompile(src, strlen(src), nullptr, nullptr, nullptr, "main", "vs_5_0", 0, 0, &b, nullptr); dev->CreateVertexShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &vs);
        CD3D11_SAMPLER_DESC sd(D3D11_DEFAULT); dev->CreateSamplerState(&sd, &ss); CD3D11_RASTERIZER_DESC rd(D3D11_DEFAULT); rd.CullMode = D3D11_CULL_NONE; dev->CreateRasterizerState(&rd, &rs);
    }
    float g[128]{}, pv[512]{}; memcpy(g + 64, &color, 16); g[68] = power;
    auto buf = [](const void* d, UINT n) { CD3D11_BUFFER_DESC bd(n, D3D11_BIND_CONSTANT_BUFFER); D3D11_SUBRESOURCE_DATA in{d, 0, 0}; ComPtr<ID3D11Buffer> b; dev->CreateBuffer(&bd, &in, &b); return b; };
    auto cb = buf(g, sizeof g), cv = buf(pv, sizeof pv); CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_R32G32B32A32_FLOAT, w, h, 1, 1, D3D11_BIND_RENDER_TARGET); ComPtr<ID3D11Texture2D> t[2], r; ComPtr<ID3D11RenderTargetView> rv[2];
    float none[4]{}; ctx->ClearState(); for (int i = 0; i < 2; i++) { dev->CreateTexture2D(&td, nullptr, &t[i]); dev->CreateRenderTargetView(t[i].Get(), nullptr, &rv[i]); ctx->ClearRenderTargetView(rv[i].Get(), none); }
    D3D11_VIEWPORT vp{0, 0, (float)w, (float)h, 0, 1}; ID3D11RenderTargetView* both[] = {rv[0].Get(), rv[1].Get()}; ctx->RSSetViewports(1, &vp); ctx->RSSetState(rs.Get()); ctx->OMSetRenderTargets(2, both, nullptr);
    ctx->VSSetShader(vs.Get(), nullptr, 0); ctx->PSSetShader(ps, nullptr, 0); ctx->PSSetConstantBuffers(0, 1, cb.GetAddressOf()); ctx->PSSetConstantBuffers(7, 1, cv.GetAddressOf()); ctx->PSSetSamplers(12, 1, ss.GetAddressOf()); ctx->PSSetShaderResources(0, 1, &v);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP); ctx->Draw(4, 0);
    td.BindFlags = 0; td.Usage = D3D11_USAGE_STAGING; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ; dev->CreateTexture2D(&td, nullptr, &r); std::vector<Px> o;
    for (int k = mask ? 1 : 0; k >= 0; k--) { ctx->CopyResource(r.Get(), t[k].Get()); D3D11_MAPPED_SUBRESOURCE m; ctx->Map(r.Get(), 0, D3D11_MAP_READ, 0, &m); auto& to = k ? *mask : o; to.resize(w * h); for (UINT i = 0; i < h; i++) memcpy(&to[i * w], (char*)m.pData + i * m.RowPitch, w * sizeof(Px)); ctx->Unmap(r.Get(), 0); }
    ctx->ClearState(); return o;
}
static ComPtr<ID3D11PixelShader> dcsText[8]; static ComPtr<ID3D11ShaderResourceView> dcsHog[5]; // made before the layer is there
static void testHog(int width) {
    ComPtr<ID3D11ClassLinkage> link; dev->CreateClassLinkage(&link); ComPtr<ID3D11PixelShader> ps[8]; for (int i = 2; i < 8; i++) ps[i] = pixel(i, link.Get());
    ComPtr<ID3D11ShaderResourceView> v[5]; LARGE_INTEGER c0, c1, fr; QueryPerformanceFrequency(&fr); double plain = 0, ours = 0;
    for (int i = 0; i < 5; i++) { QueryPerformanceCounter(&c0); hogTex(i, true); QueryPerformanceCounter(&c1); plain += double(c1.QuadPart - c0.QuadPart); QueryPerformanceCounter(&c0); v[i] = hogTex(i); QueryPerformanceCounter(&c1); ours += double(c1.QuadPart - c0.QuadPart); }
    std::string s = logText(); auto count = [&](const char* k) { int n = 0; for (size_t p = 0; (p = s.find(k, p)) != std::string::npos; p++) n++; return n; };
    const Px green{0, 1, 0, 1}, dim{0, 0.3f, 0, 0.4f}, yellow{0.9f, 0.18f, 0.004f, 1}, white{1, 1, 1, 0.5f}, blue{0, 0.076f, 0.209f, 1}, mfcd{0, 1, 0.032f, 1};
    if (!width) { check("switched off: nothing changes", s.find("HUD") == std::string::npos && apartBy(show(ps[2].Get(), v[0].Get(), green, 512, 512), show(dcsText[2].Get(), dcsHog[0].Get(), green, 512, 512)) == 0); return; }
    printf("     thinning all five took %.0f ms\n", (ours - plain) * 1000 / fr.QuadPart); check("quick enough while loading", (ours - plain) / fr.QuadPart < 1.5);
    check("all six shaders and exactly the five pictures recognised", count("HUD picture shader replaced") == 6 && count("HUD A-10C ") == 5);
    pixel(8); check("the menus' letters keep their shader", logText() == s);
    auto light = [](const std::vector<Px>& a) { double n = 0; for (auto& p : a) n += p.a; return n; };
    auto other = hogTex(0, true); const float R = powf((60 / 255.f + 0.055f) / 1.055f, 2.4f), G = powf((245 / 255.f + 0.055f) / 1.055f, 2.4f), B = powf((180 / 255.f + 0.055f) / 1.055f, 2.4f);
    for (int k : {2, 4, 6}) for (Px c : {green, dim, yellow, white, blue, mfcd}) for (float pw : {1.f, 0.f, 1.7f}) {
        std::vector<Px> m0, m1; auto a = show(ps[k].Get(), other.Get(), c, 256, 256, pw, &m0), b = show(dcsText[k].Get(), other.Get(), c, 256, 256, pw, &m1);
        if (apartBy(a, b) > 2e-3f || apartBy(m0, m1) > 0) { printf("     shader %d apart by %.5f\n", k, apartBy(a, b)); check("other pictures (CDU, radar warning) look exactly as before", false); }
    }
    check("other pictures (CDU, radar warning) look exactly as before, in every colour", true);
    bool tint = true, keep = true; for (int k : {2, 4, 6}) {
        for (Px c : {green, dim}) for (float pw : {1.f, 0.f}) { float f = c.g / powf(0.99f, pw); for (auto& p : show(ps[k].Get(), v[0].Get(), c, 256, 256, pw)) if (p.a > 0) tint &= fabsf(p.r - f * R) < 3e-3f && fabsf(p.g - f * G) < 3e-3f && fabsf(p.b - f * B) < 3e-3f; }
        for (Px c : {yellow, white, blue, mfcd}) for (auto& p : show(ps[k].Get(), v[3].Get(), c, 256, 256)) if (p.a > 0) keep &= fabsf(p.r - c.r / 0.99f) < 2e-3f && fabsf(p.g - c.g / 0.99f) < 2e-3f && fabsf(p.b - c.b / 0.99f) < 2e-3f;
    }
    check("HUD green becomes the chosen colour", tint); check("night yellow and the helmet's white, blue and red stay", keep);
    for (int i = 0; i < 5; i++) {
        UINT w = i < 2 ? 1024 : 512, h = i == 4 ? 24 : w; printf("     %-22s strokes", kHog[i]);
        for (int m : {0, 2, 4}) { if (i == 4 && m) break; auto a = show(ps[2].Get(), v[i].Get(), green, w >> m, h >> m), b = show(dcsText[2].Get(), dcsHog[i].Get(), green, w >> m, h >> m); double q = light(a) / light(b); printf("  1/%d size: %.2f", 1 << m, q);
            bool never = true; for (size_t n = 0; n < a.size(); n++) never &= a[n].a <= b[n].a + 0.01f; check("never wider than DCS's", never);
            if (m == 0 && i < 4) check("about the chosen width up close", fabs(q - std::min(width, 100) / 100.) < 0.13); if (m == 4) check("still readable when small", q > (width < 60 ? 0.55 : 0.7)); }
        puts("");
    }
    { auto a = show(ps[2].Get(), v[2].Get(), green, 512, 512), b = show(dcsText[2].Get(), dcsHog[2].Get(), green, 512, 512); float d = 0; for (int y = 146; y < 153; y++) for (int x = 156; x < 163; x++) d = std::max(d, fabsf(a[y * 512 + x].a - b[y * 512 + x].a)); check("the gun's aiming dot is untouched", d < 0.005f && b[149 * 512 + 159].a > 0.5f); }
    // for looking at: letters and symbols, DCS's on the left, at about three times the size of the headset
    std::vector<uint8_t> out(1024 * 1024 * 4, 255); auto srgb = [](float x) { x = std::clamp(x, 0.f, 1.f); return (uint8_t)(255 * (x <= 0.0031308f ? 12.92f * x : 1.055f * powf(x, 1 / 2.4f) - 0.055f) + 0.5f); };
    for (int side = 0; side < 2; side++) for (int part = 0; part < 2; part++) {
        auto a = show(side ? ps[2].Get() : dcsText[2].Get(), side ? v[part ? 2 : 0].Get() : dcsHog[part ? 2 : 0].Get(), green, 512, 512); const float bg[] = {0.05f, 0.10f, 0.18f};
        for (int y = 0; y < 512; y++) for (int x = 0; x < 512; x++) { auto& p = a[y * 512 + x]; float c[] = {p.r, p.g, p.b}; auto* o = &out[((y + part * 512) * 1024 + x + side * 512) * 4]; for (int j = 0; j < 3; j++) o[2 - j] = srgb(c[j] * p.a + bg[j] * (1 - p.a)); }
    }
    if (width == 42) savePng(L"build/hog.png", out, 1024, 1024);
}

// ---- picture filter ----
static void put(const char* s) { FILE* f = _wfopen(L"dist\\gazeradio.ini", L"w"); fputs(s, f); fclose(f); }
static void testPicture(XrNegotiateApiLayerRequest& rq, XrInstance inst) {
    PFN_xrCreateSwapchain mk; PFN_xrDestroySwapchain rm; PFN_xrAcquireSwapchainImage aq; PFN_xrWaitSwapchainImage wt; PFN_xrReleaseSwapchainImage rl;
    auto get = [&](const char* n, auto& f) { rq.getInstanceProcAddr(inst, n, (PFN_xrVoidFunction*)&f); };
    get("xrCreateSwapchain", mk); get("xrDestroySwapchain", rm); get("xrAcquireSwapchainImage", aq); get("xrWaitSwapchainImage", wt); get("xrReleaseSwapchainImage", rl);
    const UINT w = 2164, h = 2316; XrSwapchainCreateInfo ci{XR_TYPE_SWAPCHAIN_CREATE_INFO}; ci.usageFlags = 0x21; ci.format = 29; ci.sampleCount = ci.faceCount = ci.arraySize = ci.mipCount = 1; ci.width = w; ci.height = h;
    XrSwapchain eye[2], tiny, odd; check("eye pictures", XR_SUCCEEDED(mk((XrSession)0x10, &ci, &eye[0])) && XR_SUCCEEDED(mk((XrSession)0x10, &ci, &eye[1])));
    ci.width = ci.height = 256; mk((XrSession)0x10, &ci, &tiny); ci.width = w; ci.height = h; ci.format = 10; mk((XrSession)0x10, &ci, &odd);
    auto show = [&](XrSwapchain s, const std::vector<uint8_t>& px) { uint32_t i; aq(s, nullptr, &i); wt(s, nullptr); auto* c = (SC*)s; ctx->UpdateSubresource(c->t[i].Get(), 0, nullptr, px.data(), c->w * 4, 0); rl(s, nullptr); return readback(s); };
    auto same = [](const std::vector<uint8_t>& a, const std::vector<uint8_t>& b, int by) { for (size_t i = 0; i < a.size(); i++) if (abs(a[i] - b[i]) > by) return false; return true; };
    std::vector<uint8_t> ramp(w * h * 4, 255); for (UINT y = 0; y < h; y++) for (UINT x = 0; x < w; x++) for (int c = 0; c < 3; c++) ramp[(y * w + x) * 4 + c] = (uint8_t)(y * 256 / h);
    // tones, with nothing but highlights and whites: a flat step per brightness
    auto r = show(eye[0], ramp); auto tone = [&](int v) { return (int)r[((UINT)((v + 0.5f) * h / 256) * w + w / 2) * 4]; };
    printf("     brightness 64>%d 128>%d 192>%d 230>%d 255>%d\n", tone(64), tone(128), tone(192), tone(230), tone(255));
    check("bright parts come down, dark ones stay", tone(255) < 235 && tone(255) > 200 && tone(230) < 222 && abs(tone(64) - 64) <= 3 && tone(128) > 120);
    bool up = true; for (int v = 1; v < 256; v++) up &= tone(v) >= tone(v - 1) - 1; check("brighter stays brighter", up);
    put("[picture]\nenabled=1\nclarity=0\nsharpness=0\nhighlights=1\nwhites=1\nwarmth=0\n"); Sleep(1100); r = show(eye[0], ramp);
    up = true; for (int v = 1; v < 256; v++) up &= tone(v) >= tone(v - 1) - 1; check("also at full strength, changed while running", up && tone(255) < 215);
    std::vector<uint8_t> little(256 * 256 * 4, 250); check("small and unknown pictures are left alone", show(tiny, little) == little && show(odd, ramp) == ramp);
    put("[picture]\nenabled=1\nclarity=0\nsharpness=0\nhighlights=0\nwhites=0\n"); Sleep(1100); check("all at zero changes nothing", show(eye[0], ramp) == ramp);
    // DCS's own picture
    std::vector<uint8_t> shot(w * h * 4); FILE* f = fopen("build/shot.raw", "rb"); bool real = f && fread(shot.data(), 1, shot.size(), f) == shot.size(); if (f) fclose(f); if (!real) for (UINT i = 0; i < w * h; i++) { UINT x = i % w, y = i / w; uint8_t v = (uint8_t)(((x / 40 + y / 40) & 1) * 120 + x * 100 / w); shot[i * 4] = shot[i * 4 + 1] = shot[i * 4 + 2] = v; shot[i * 4 + 3] = 255; }
    put("[picture]\nenabled=1\n"); Sleep(1100);
    // DCS's compute state must survive
    const char* cs = "RWTexture2D<float> o : register(u0); [numthreads(1,1,1)] void main() { o[uint2(0,0)] = 1; }"; ComPtr<ID3DBlob> b; D3DCompile(cs, strlen(cs), nullptr, nullptr, nullptr, "main", "cs_5_0", 0, 0, &b, nullptr); ComPtr<ID3D11ComputeShader> own, now; dev->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &own);
    CD3D11_BUFFER_DESC bd(16, D3D11_BIND_CONSTANT_BUFFER); ComPtr<ID3D11Buffer> cb, cbNow; dev->CreateBuffer(&bd, nullptr, &cb);
    CD3D11_TEXTURE2D_DESC td(DXGI_FORMAT_R32_FLOAT, 4, 4, 1, 1, D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE); ComPtr<ID3D11Texture2D> t1, t2; dev->CreateTexture2D(&td, nullptr, &t1); dev->CreateTexture2D(&td, nullptr, &t2); ComPtr<ID3D11UnorderedAccessView> ua, uaNow; dev->CreateUnorderedAccessView(t1.Get(), nullptr, &ua); ComPtr<ID3D11ShaderResourceView> sv, svNow; dev->CreateShaderResourceView(t2.Get(), nullptr, &sv);
    ctx->CSSetShader(own.Get(), nullptr, 0); ctx->CSSetConstantBuffers(0, 1, cb.GetAddressOf()); ctx->CSSetUnorderedAccessViews(0, 1, ua.GetAddressOf(), nullptr); ctx->CSSetShaderResources(1, 1, sv.GetAddressOf());
    auto a = show(eye[0], shot), a2 = show(eye[1], shot);
    ctx->CSGetShader(&now, nullptr, nullptr); ctx->CSGetConstantBuffers(0, 1, &cbNow); ctx->CSGetUnorderedAccessViews(0, 1, &uaNow); ctx->CSGetShaderResources(1, 1, &svNow);
    check("DCS's compute state is as it was", now == own && cbNow == cb && uaNow == ua && svNow == sv); ctx->ClearState();
    check("both eyes get the same treatment", a == a2 && a != shot); check("alpha is kept", a[3] == shot[3]);
    for (auto* n : {"build/shot_before.raw", "build/shot_after.raw"}) { FILE* o = fopen(n, "wb"); auto& p = n[11] == 'b' ? shot : a; fwrite(p.data(), 1, p.size(), o); fclose(o); }
    // cost
    CD3D11_QUERY_DESC qd(D3D11_QUERY_TIMESTAMP), qj(D3D11_QUERY_TIMESTAMP_DISJOINT); ComPtr<ID3D11Query> q0, q1, qq; dev->CreateQuery(&qd, &q0); dev->CreateQuery(&qd, &q1); dev->CreateQuery(&qj, &qq);
    double best = 1e9, cpu = 1e9; for (int k = 0; k < 30; k++) {
        LARGE_INTEGER c0, c1, fr; QueryPerformanceFrequency(&fr); ctx->Begin(qq.Get()); ctx->End(q0.Get()); double us = 0;
        for (auto s : eye) { uint32_t i; aq(s, nullptr, &i); wt(s, nullptr); QueryPerformanceCounter(&c0); rl(s, nullptr); QueryPerformanceCounter(&c1); us += (c1.QuadPart - c0.QuadPart) * 1e6 / fr.QuadPart; }
        ctx->End(q1.Get()); ctx->End(qq.Get()); ctx->Flush(); D3D11_QUERY_DATA_TIMESTAMP_DISJOINT dj; UINT64 x, y; while (ctx->GetData(qq.Get(), &dj, sizeof dj, 0) != S_OK) Sleep(0); ctx->GetData(q0.Get(), &x, 8, 0); ctx->GetData(q1.Get(), &y, 8, 0);
        if (!dj.Disjoint) best = std::min(best, (y - x) * 1000.0 / dj.Frequency); cpu = std::min(cpu, us);
    }
    printf("     both eyes: %.2f ms GPU, %.0f us CPU\n", best, cpu); check("costs little", best < 1.0 && cpu < 500);
    for (auto s : {eye[0], eye[1], tiny, odd}) rm(s);
    check("no complaints in the log", logText().find("PICTURE off") == std::string::npos && logText().find("PICTURE shader") == std::string::npos);
}

// The flat-screen file. flat, flat42: run as build\flatrun\DCS.exe, away from it, so that DCS's own look can be drawn first to compare.
// flatreal: run as build\flat\DCS.exe, beside it, as in DCS: Windows itself loads it. No session, no network, so it may run beside DCS.
static int testFlat(const wchar_t* mode) {
    int width = _wtoi(mode + 4); bool vr = !wcscmp(mode, L"flatvr"), other = !wcscmp(mode, L"flatother"); g_logName = L"build\\flat\\gazeradio-flat.log"; if (wcscmp(mode, L"flatreal")) DeleteFileW(g_logName); DeleteFileW(L"build\\flat\\gazeradio.ini");
    if (width) { FILE* f = _wfopen(L"build\\flat\\gazeradio.ini", L"w"); fprintf(f, "[hud]\nenabled=0\ncolor=60,245,180\nwidth=%.2f\n", width / 100.f); fclose(f); }
    // GAZERADIO_FLAT_DIR=build\flat\ comes from whoever starts this
    if (!wcscmp(mode, L"flatreal")) {
        HMODULE m = GetModuleHandleW(L"dxgi.dll"); wchar_t at[MAX_PATH]{}; GetModuleFileNameW(m, at, MAX_PATH); check("Windows loads the file beside the program", wcsstr(at, L"build\\flat\\dxgi.dll") != nullptr);
        ComPtr<IDXGIFactory1> f; ComPtr<IDXGIAdapter1> ad; check("graphics factory", SUCCEEDED(CreateDXGIFactory1(IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumAdapters1(0, &ad)));
        dev.Reset(); ctx.Reset(); check("graphics device", SUCCEEDED(D3D11CreateDevice(ad.Get(), D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)));
        HWND w = CreateWindowW(L"STATIC", L"", WS_POPUP, 0, 0, 64, 64, nullptr, nullptr, nullptr, nullptr); DXGI_SWAP_CHAIN_DESC sd{}; sd.BufferCount = 2; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.OutputWindow = w; sd.SampleDesc.Count = 1; sd.Windowed = TRUE; sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        ComPtr<IDXGISwapChain> sc; check("window picture", SUCCEEDED(f->CreateSwapChain(dev.Get(), &sd, &sc)) && SUCCEEDED(sc->Present(0, 0)));
        for (int i = 2; i < 8; i++) pixel(i); for (int i = 0; i < 5; i++) hogTex(i); pixel(10); pixel(13); shape(); std::string s = logText();
        check("HUD shaders and A-10C pictures taken over", s.find("HUD line shader replaced") != std::string::npos && s.find("HUD line shape replaced") != std::string::npos && s.find("HUD picture shader replaced") != std::string::npos && s.find("HUD dashes thinned") != std::string::npos);
        return 0;
    }
    wchar_t sys[MAX_PATH]; GetSystemDirectoryW(sys, MAX_PATH); wcscat_s(sys, L"\\dxgi.dll"); HMODULE win = LoadLibraryW(sys), ours = LoadLibraryW(L"build\\flat\\dxgi.dll"); 
    check("both files load side by side", win && ours && win != ours);
    auto* dos = (BYTE*)win; auto* nt = (IMAGE_NT_HEADERS*)(dos + ((IMAGE_DOS_HEADER*)dos)->e_lfanew); auto* ex = (IMAGE_EXPORT_DIRECTORY*)(dos + nt->OptionalHeader.DataDirectory[0].VirtualAddress); bool all = true; int same = 0;
    for (DWORD i = 0; i < ex->NumberOfNames; i++) { auto* n = (const char*)dos + ((DWORD*)(dos + ex->AddressOfNames))[i]; auto p = GetProcAddress(ours, n); if (!p) printf("     missing: %s\n", n); all &= p != nullptr; same += p == GetProcAddress(win, n); }
    printf("     %lu functions, %d straight to Windows\n", ex->NumberOfNames, same); check("every function of Windows' file is there", all && same == (int)ex->NumberOfNames - 3);
    // DCS's own first: a device made by Windows itself, before ours has been called
    for (int i = 2; i < 8; i++) dcsText[i] = pixel(i); for (int i = 0; i < 5; i++) dcsHog[i] = hogTex(i); dcsLine = pixel(13); dcsFlat = pixel(10); dcsShape = shape();
    check("nothing starts before DCS asks", logText().empty() || logText().find("replaced") == std::string::npos);
    LARGE_INTEGER c0, c1, fr; QueryPerformanceFrequency(&fr); QueryPerformanceCounter(&c0); ComPtr<IDXGIFactory1> f; ComPtr<IDXGIAdapter1> ad;
    check("DCS gets a working graphics factory", SUCCEEDED(((HRESULT(WINAPI*)(REFIID, void**))GetProcAddress(ours, "CreateDXGIFactory1"))(IID_PPV_ARGS(&f))) && SUCCEEDED(f->EnumAdapters1(0, &ad)));
    QueryPerformanceCounter(&c1); printf("     start took %.0f ms\n", (c1.QuadPart - c0.QuadPart) * 1000. / fr.QuadPart);
    if (other) { pixel(13); hogTex(0); check("does nothing in other programs", logText().empty()); return 0; }
    check("started", logText().find("HUD lines: colour 60,245,180") != std::string::npos);
    if (vr) { check("VR layer there", LoadLibraryW(L"build\\flat\\gazeradio.dll") != nullptr); std::string s = logText(); auto a = pixel(13); pixel(2); hogTex(0); check("stands aside in VR", logText() == s && apartBy(draw(dcsShape.Get(), a.Get(), {1 / 255.f, 1, 2 / 255.f, 1}, 64, 64), draw(dcsShape.Get(), dcsLine.Get(), {1 / 255.f, 1, 2 / 255.f, 1}, 64, 64)) == 0); return 0; }
    testHud(width ? width : 42); testHog(width ? width : 42); return 0;
}

int wmain(int argc, wchar_t** argv) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (argc > 3 && !wcscmp(argv[3], L"rgba")) g_fmt = 29;
    hornetOn = argc > 3 && !wcscmp(argv[3], L"hornet");
    for (auto& j : jets) if (argc > 3 && !wcscmp(argv[3], j.mode)) jetOn = &j;
    pressOn = jetOn || hornetOn || (argc > 3 && !wcscmp(argv[3], L"press"));
    touchOn = pressOn || (argc > 3 && !wcscmp(argv[3], L"touch"));
    handsOn = touchOn || (argc > 3 && !wcscmp(argv[3], L"hands"));
    SetEnvironmentVariableW(L"GAZERADIO_FORCE", L"1");
    bool dbg = SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_DEBUG, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx));
    printf("     D3D debug layer %s\n", dbg ? "on" : "not installed");
    check("D3D11 device", dbg || SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx))
        || SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx)));
    if (argc > 3 && !wcsncmp(argv[3], L"flat", 4)) { testFlat(argv[3]); printf("%d checks passed\n", checks); return 0; }
    WSADATA wd; WSAStartup(0x202, &wd);
    sockaddr_in a{}; a.sin_family = AF_INET; a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    rx = socket(AF_INET, SOCK_DGRAM, 0); a.sin_port = htons(47812); check("bridge port free", bind(rx, (sockaddr*)&a, sizeof a) == 0 || (argc > 3 && (!wcsncmp(argv[3], L"hud", 3) || !wcsncmp(argv[3], L"hog", 3))));
    u_long nb = 1; ioctlsocket(rx, FIONBIO, &nb);
    tx = socket(AF_INET, SOCK_DGRAM, 0); a.sin_port = htons(47811); connect(tx, (sockaddr*)&a, sizeof a);

    DeleteFileW(L"dist\\gazeradio.ini"); // settings the layer saves beside the test DLL
    if (touchOn) { FILE* f = _wfopen(L"dist\\gazeradio.ini", L"w"); fputs(pressOn ? "[touch]\nenabled=1\n" : "[touch]\ntest=1\n", f); fclose(f); subHalf = 0.027f; }
    perfOn = argc > 3 && !wcscmp(argv[3], L"perf");
    if (perfOn) { FILE* f = _wfopen(L"dist\\gazeradio.ini", L"w"); fputs("[perf]\nenabled=1\n", f); fclose(f); }
    int slim = argc > 3 && !wcsncmp(argv[3], L"slim", 4) ? argv[3][4] - '0' : -1; // slim0 = no list, slim1, slim2
    if (slim >= 0) {
        FILE* f = _wfopen(L"dist\\gazeradio.ini", L"w"); fprintf(f, "[perf]\nenabled=1\n[slim]\nlevel=%d\n", slim ? slim : 1); fclose(f);
        DeleteFileW(L"dist\\keep_sharp.txt"); if (slim) { f = _wfopen(L"dist\\keep_sharp.txt", L"w"); fprintf(f, "%016llx cockpit.dds\n", (unsigned long long)fill(106)); fclose(f); }
    }
    int hud = argc > 3 && !wcsncmp(argv[3], L"hud", 3) ? _wtoi(argv[3] + 3) : -1; // hud0 = off, hud42, hud120: width in percent
    if (hud >= 0) { FILE* f = _wfopen(L"dist\\gazeradio.ini", L"w"); fprintf(f, "[hud]\nenabled=%d\ncolor=60,245,180\nwidth=%.2f\n", hud > 0, hud / 100.f); fclose(f); dcsLine = pixel(13); dcsFlat = pixel(10); dcsShape = shape(); }
    int hog = argc > 3 && !wcsncmp(argv[3], L"hog", 3) ? _wtoi(argv[3] + 3) : -1; // the same for the A-10C
    bool hogVr = hog >= 0 && wcsstr(argv[3], L"vr"); // hog42vr: goes on to start VR
    if (hog >= 0) { FILE* f = _wfopen(L"dist\\gazeradio.ini", L"w"); fprintf(f, "[hud]\nenabled=%d\ncolor=60,245,180\nwidth=%.2f\n", hog > 0, hog / 100.f); fclose(f); for (int i = 2; i < 8; i++) dcsText[i] = pixel(i); for (int i = 0; i < 5; i++) dcsHog[i] = hogTex(i); }
    bool pict = argc > 3 && !wcscmp(argv[3], L"picture"); if (pict) { g_fmt = 29; put("[picture]\nenabled=1\nclarity=0\nsharpness=0\n"); }
    double plainUs = 1e9; if (perfOn) for (int i = 0; i < 5; i++) plainUs = std::min(plainUs, makeTextures(2000));
    HMODULE dll = LoadLibraryW(argv[1]); check("dll loads", dll != nullptr);
    auto neg = (PFN_xrNegotiateLoaderApiLayerInterface)GetProcAddress(dll, "xrNegotiateLoaderApiLayerInterface");
    XrNegotiateLoaderInfo li{XR_LOADER_INTERFACE_STRUCT_LOADER_INFO, 1, sizeof li, 1, 1, XR_API_VERSION_1_0, XR_API_VERSION_1_1};
    XrNegotiateApiLayerRequest rq{XR_LOADER_INTERFACE_STRUCT_API_LAYER_REQUEST, 1, sizeof rq};
    check("negotiates", neg && XR_SUCCEEDED(neg(&li, "XR_APILAYER_NOVENDOR_gazeradio", &rq)));
    XrApiLayerNextInfo ni{XR_LOADER_INTERFACE_STRUCT_API_LAYER_NEXT_INFO, 1, sizeof ni, "x", mGIPA, mCreateInst, nullptr};
    XrApiLayerCreateInfo ci{XR_LOADER_INTERFACE_STRUCT_API_LAYER_CREATE_INFO, 1, sizeof ci}; ci.nextInfo = &ni;
    XrInstanceCreateInfo ic{XR_TYPE_INSTANCE_CREATE_INFO}; strcpy_s(ic.applicationInfo.applicationName, "test");
    XrInstance inst; check("instance", XR_SUCCEEDED(rq.createApiLayerInstance(&ic, &ci, &inst)));
    PFN_xrCreateSession cs; PFN_xrDestroySession ds;
    rq.getInstanceProcAddr(inst, "xrCreateSession", (PFN_xrVoidFunction*)&cs); rq.getInstanceProcAddr(inst, "xrDestroySession", (PFN_xrVoidFunction*)&ds);
    rq.getInstanceProcAddr(inst, "xrEndFrame", (PFN_xrVoidFunction*)&endFrame);
    if (hud >= 0) { testHud(hud); DeleteFileW(L"dist\\gazeradio.ini"); printf("%d checks passed\n", checks); return 0; } // no session: nothing is sent, so this may run beside DCS
    if (hog >= 0) { testHog(hog); if (!hogVr) { DeleteFileW(L"dist\\gazeradio.ini"); printf("%d checks passed\n", checks); return 0; } } // before any session: VR switched on, but played on the flat screen
    XrGraphicsBindingD3D11KHR gb{XR_TYPE_GRAPHICS_BINDING_D3D11_KHR, nullptr, dev.Get()};
    XrSessionCreateInfo si{XR_TYPE_SESSION_CREATE_INFO, &gb}; XrSession ses;
    check("session", XR_SUCCEEDED(cs(inst, &si, &ses))); 
    frames(30); check("nothing drawn while closed", layerCount == 1);
    check("hand trackers only when offered", liveHands == (handsOn ? 2 : 0));

    if (pict) { testPicture(rq, inst); ds(ses); check("all released", liveSC == 0 && protoErr == 0); DeleteFileW(L"dist\\gazeradio.ini"); printf("%d checks passed\n", checks); return 0; }
    if (hog >= 0) { ds(ses); DeleteFileW(L"dist\\gazeradio.ini"); printf("%d checks passed\n", checks); return 0; }
    if (slim >= 0) { testSlim(inst, ses, ds, cs, si, slim); return 0; }
    if (perfOn) { testPerf(rq, inst, ses, ds, cs, si, dll, plainUs); return 0; }

    std::string m1 = "GR1\t1\t1\t1\tMain\n1\tffffff\tFlight...\n2\tffffff\tWingman 2...\n5\t00ff00\tATC - Batumi (131 MHz AM)...\n6\tffffff\tTanker - Texaco 1-1 (251 MHz AM)...\n8\tff6060\tGround Crew...\n10\tffffff\tOther...\n12\tffffff\tExit";
    waitTimeouts = 3;
    std::string h = frames(40, m1);
    check("panel and cursor drawn after a slow runtime", layerCount == 3 && quads.size() == 2);
    check("panel 1.2 m ahead", fabsf(quads[0].pose.position.z + 1.2f) < 1e-4f);
    check("centre selects nothing", h == "GH1 1 0");
    XrPosef anchor = quads[0].pose;
    look(150, 9); h = frames(20, m1); check("gaze at 5 o'clock picks F5", h == "GH1 1 5");
    check("panel stays put while looking around", !memcmp(&anchor, &quads[0].pose, sizeof anchor));
    savePng(argv[2], readback(quads[0].subImage.swapchain), 1536, 1024);
    look(166.5f, 9); h = frames(20, m1); check("hysteresis holds F5 at the edge", h == "GH1 1 5");
    look(180, 9); h = frames(20, m1); check("moves on to F6", h == "GH1 1 6");
    look(210, 9); h = frames(20, m1); check("empty slot selects nothing", h == "GH1 1 0");
    look(0, 9); h = frames(20, m1); check("12 o'clock is Exit", h == "GH1 1 12");
    look(30, 9); h = frames(20, m1); check("F1", h == "GH1 1 1");
    std::string m2 = "GR1\t9\t2\t1\tMain. Flight\n1\tffffff\tEngage...\n2\tffffff\tGo to...\n11\tffffff\tPrevious Menu\n12\tffffff\tExit";
    h = frames(20, m2); check("new submenu does not highlight under a still gaze", h == "GH1 2 0");
    look(60, 9); h = frames(20, m2); check("after moving, highlights again", h == "GH1 2 2");
    look(330, 9); h = frames(20, m2); check("11 o'clock is Previous", h == "GH1 2 11");
    look(90, 80); h = frames(20, m2); check("looking far away selects nothing", h == "GH1 2 0");
    sendMenu("GR1\t10\t2\t0\t\n"); frames(5); check("closes", layerCount == 1);
    head = {{0, 0.38268343f, 0, 0.92387953f}, {0.1f, 0, 0}}; // turned 45 deg left
    h = frames(20, m2); check("reopens where you look", quads.size() == 2 && quads[0].pose.position.x < -0.7f && h == "GH1 2 0");
    frames(150); check("hides when DCS stops sending", layerCount == 1);
    if (touchOn) {
        PFN_xrLocateViews lv; rq.getInstanceProcAddr(inst, "xrLocateViews", (PFN_xrVoidFunction*)&lv);
        XrViewState vs{XR_TYPE_VIEW_STATE}; XrView v[2]{{XR_TYPE_VIEW}, {XR_TYPE_VIEW}}; uint32_t vn = 0; lv(ses, nullptr, &vs, 2, &vn, v);
        jetOn ? testJet() : hornetOn ? testHornet() : pressOn ? testPress() : testTouch(); DeleteFileW(L"dist\\gazeradio.ini");
    } else if (handsOn) {
        testCdu(argv[4]);
        ds(ses); check("session for reload", XR_SUCCEEDED(cs(inst, &si, &ses))); // as after restarting DCS
        cduFrames(20); openClose(); check("place survives a restart", cduShown() && apart(quads[0].pose.position, dropped.position) < 0.001f);
        closesocket(crx); DeleteFileW(L"dist\\gazeradio.ini");
    }
    ds(ses); check("all OpenXR objects released", liveSC == 0 && liveSpace == 0 && liveHands == 0);
    check("no protocol errors", protoErr == 0);
    if (dbg) {
        ComPtr<ID3D11InfoQueue> iq; dev.As(&iq); int bad = 0;
        for (UINT64 i = 0; i < iq->GetNumStoredMessages(); i++) {
            SIZE_T sz = 0; iq->GetMessage(i, nullptr, &sz); std::vector<char> b(sz); auto* m = (D3D11_MESSAGE*)b.data(); iq->GetMessage(i, m, &sz);
            if (m->Severity <= D3D11_MESSAGE_SEVERITY_WARNING) { bad++; printf("D3D: %s\n", m->pDescription); }
        }
        check("no D3D errors or warnings", bad == 0);
    }
    printf("%d checks passed, longest xrEndFrame %.2f ms\n", checks, maxMs);
    return 0;
}

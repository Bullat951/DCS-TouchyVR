// ---- picture filter: clarity, sharpness, highlights, whites, warmth ----
// Works on the finished picture of each eye, just before DCS hands it to the headset: copy it, run one small compute shader,
// copy the result back. No drawing calls, no extra layers; anything unexpected turns it off and leaves DCS's picture alone.
struct Picture {
    bool on = false, broken = false, active = true, keyWas = false, upWas = false, downWas = false;
    float clarity = 0.35f, sharp = 0.3f, high = 0.4f, white = 0.3f, warm = 0, strength = 1;
    struct Chain { std::vector<ID3D11Texture2D*> img; std::deque<uint32_t> held; UINT w = 0, h = 0; bool use = false; };
    std::map<XrSwapchain, Chain> chains;
    XrSwapchain first = XR_NULL_HANDLE;
    UINT w = 0, h = 0;                                 // size the textures below were made for
    ComPtr<ID3D11Texture2D> in, out;
    ComPtr<ID3D11ShaderResourceView> inV, smallV, blurV;
    ComPtr<ID3D11UnorderedAccessView> outV, smallU, blurU;
    ComPtr<ID3D11ComputeShader> down8, down4, main;
    ComPtr<ID3D11SamplerState> clampS;
    ComPtr<ID3D11Buffer> cb;
    FILETIME stamp{}; Clock::time_point nextLook{};
    std::mutex mx;
};
static Picture& g_pic = *new Picture;

static const char kPicShader[] = R"(
Texture2D<float4> A : register(t0); Texture2D<float> B : register(t1); SamplerState S : register(s0);
cbuffer C : register(b0) { float2 size, blurSize; float clarity, sharp, high, white; float3 tint; float pad; };
static const float3 Y = float3(0.2126, 0.7152, 0.0722);
float enc(float v) { return pow(max(v, 0), 1 / 2.2); }
#if PASS == 0
RWTexture2D<float> O : register(u0);
[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {  // brightness of blocks of 8 x 8
    float s = 0;
    [unroll] for (int y = 0; y < 4; y++) [unroll] for (int x = 0; x < 4; x++) s += dot(A.SampleLevel(S, (id.xy * 8 + float2(x, y) * 2 + 1) / size, 0).rgb, Y);
    O[id.xy] = s / 16;
}
#elif PASS == 1
RWTexture2D<float> O : register(u0);
[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) { // and of 32 x 32
    float s = 0; float2 n; B.GetDimensions(n.x, n.y);
    [unroll] for (int y = 0; y < 2; y++) [unroll] for (int x = 0; x < 2; x++) s += B.SampleLevel(S, (id.xy * 4 + float2(x, y) * 2 + 1) / n, 0);
    O[id.xy] = s / 4;
}
#else
RWTexture2D<unorm float4> O : register(u0);
float around(float2 p) {                               // smooth surroundings, about 2 degrees wide
    float2 t = p / 32 - 0.5, f = frac(t), b = floor(t);
    float2 w0 = (1 - f) * (1 - f) * (1 - f) / 6, w1 = (4 - 6 * f * f + 3 * f * f * f) / 6, w3 = f * f * f / 6, w2 = 1 - w0 - w1 - w3;
    float2 g0 = w0 + w1, g1 = w2 + w3, a = (b - 0.5 + w1 / g0) / blurSize, c = (b + 1.5 + w3 / g1) / blurSize;
    return g0.y * (g0.x * B.SampleLevel(S, a, 0) + g1.x * B.SampleLevel(S, float2(c.x, a.y), 0)) + g1.y * (g0.x * B.SampleLevel(S, float2(a.x, c.y), 0) + g1.x * B.SampleLevel(S, c, 0));
}
float at(int2 p) { return enc(dot(A.Load(int3(clamp(p, 0, int2(size) - 1), 0)).rgb, Y)); }
[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
    int2 p = id.xy; if (any(p >= int2(size))) return;
    float4 src = A.Load(int3(p, 0)); float y0 = dot(src.rgb, Y), l0 = enc(y0), l = l0;
    float n = at(p + int2(0, -1)), s = at(p + int2(0, 1)), e = at(p + int2(1, 0)), w = at(p + int2(-1, 0));
    float lo = min(l0, min(min(n, s), min(e, w))), hi = max(l0, max(max(n, s), max(e, w)));
    l = clamp(l + sharp * (l0 - (n + s + e + w) / 4), lo - 0.02, hi + 0.02);       // fine detail, without bright rims
    float d = l0 - enc(around(p + 0.5));
    l += clarity * 0.6 * d / (1 + 3 * abs(d)) * saturate(4 * l0 * (1 - l0));        // against the surroundings, mostly in the middle tones
    l = saturate(l);
    l -= high * 0.45 * smoothstep(0.5, 1, l) * (l - 0.5);
    l *= 1 - 0.25 * white * l * l;
    float3 c = src.rgb * (pow(l, 2.2) / max(y0, 1e-5)); if (y0 < 1e-5) c = src.rgb;
    c = saturate(c * tint);
    c = c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1 / 2.4) - 0.055;
    float grain = frac(52.9829189 * frac(dot(float2(p), float2(0.06711056, 0.00583715)))) - 0.5; // hides steps in the sky
    O[p] = float4(c + (y0 < 1e-5 ? 0 : grain / 255), src.a);
}
#endif
)";

static void picRead() {
    std::wstring ini = dllDir() + L"gazeradio.ini";
    auto num = [&](const wchar_t* k, float d, float lo, float hi) {
        wchar_t b[64]{}, *e = nullptr; GetPrivateProfileStringW(L"picture", k, L"", b, 64, ini.c_str());
        float v = wcstof(b, &e); return e == b || !std::isfinite(v) ? d : std::clamp(v, lo, hi);
    };
    g_pic.clarity = num(L"clarity", 0.35f, 0, 1); g_pic.sharp = num(L"sharpness", 0.3f, 0, 1); g_pic.high = num(L"highlights", 0.4f, 0, 1);
    g_pic.white = num(L"whites", 0.3f, 0, 1); g_pic.warm = num(L"warmth", 0, -1, 1); g_pic.strength = num(L"strength", 1, 0, 2);
    Log("PICTURE clarity %.2f, sharpness %.2f, highlights %.2f, whites %.2f, warmth %.2f, strength %.2f", g_pic.clarity, g_pic.sharp, g_pic.high, g_pic.white, g_pic.warm, g_pic.strength);
}
static void picStart() { g_pic.on = GetPrivateProfileIntW(L"picture", L"enabled", 0, (dllDir() + L"gazeradio.ini").c_str()) == 1; }

// once per frame: keys, and settings that were changed in the file while flying
static void picControls() {
    auto down = [](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; };
    bool mod = down(VK_CONTROL) && down(VK_SHIFT) && down(VK_MENU), key = mod && down('F'), up = mod && down(VK_PRIOR), dn = mod && down(VK_NEXT);
    if (key && !g_pic.keyWas) { g_pic.active = !g_pic.active; Log("PICTURE switched %s", g_pic.active ? "on" : "off"); }
    int step = (up && !g_pic.upWas) - (dn && !g_pic.downWas);
    g_pic.keyWas = key; g_pic.upWas = up; g_pic.downWas = dn;
    std::wstring ini = dllDir() + L"gazeradio.ini";
    if (step) {
        g_pic.strength = std::clamp(g_pic.strength + step * 0.25f, 0.f, 2.f); wchar_t b[16]; swprintf_s(b, L"%.2f", g_pic.strength);
        WritePrivateProfileStringW(L"picture", L"strength", b, ini.c_str());
    }
    auto now = Clock::now(); if (now < g_pic.nextLook) return;
    g_pic.nextLook = now + std::chrono::seconds(1);
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (GetFileAttributesExW(ini.c_str(), GetFileExInfoStandard, &a) && CompareFileTime(&a.ftLastWriteTime, &g_pic.stamp)) { g_pic.stamp = a.ftLastWriteTime; picRead(); }
}

static bool picMake(ID3D11Device* dev, UINT w, UINT h) {
    if (!g_pic.main) {
        ComPtr<ID3D11ComputeShader>* sh[] = {&g_pic.down8, &g_pic.down4, &g_pic.main};
        for (int i = 0; i < 3; i++) {
            char n[4]; snprintf(n, 4, "%d", i); D3D_SHADER_MACRO m[] = {{"PASS", n}, {nullptr, nullptr}}; ComPtr<ID3DBlob> b, err;
            if (FAILED(D3DCompile(kPicShader, sizeof kPicShader - 1, "picture", m, nullptr, "main", "cs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &b, &err))) { Log("PICTURE shader: %s", err ? (const char*)err->GetBufferPointer() : "failed"); return false; }
            if (FAILED(dev->CreateComputeShader(b->GetBufferPointer(), b->GetBufferSize(), nullptr, &*sh[i]))) return false;
        }
        CD3D11_SAMPLER_DESC sd(D3D11_DEFAULT); if (FAILED(dev->CreateSamplerState(&sd, &g_pic.clampS))) return false; // linear, clamped
        CD3D11_BUFFER_DESC bd(48, D3D11_BIND_CONSTANT_BUFFER); if (FAILED(dev->CreateBuffer(&bd, nullptr, &g_pic.cb))) return false;
    }
    if (g_pic.w == w && g_pic.h == h) return true;
    g_pic.w = g_pic.h = 0;
    auto tex = [&](UINT tw, UINT th, DXGI_FORMAT f, UINT bind, ComPtr<ID3D11Texture2D>& t) { CD3D11_TEXTURE2D_DESC d(f, tw, th, 1, 1, bind); t.Reset(); return SUCCEEDED(dev->CreateTexture2D(&d, nullptr, &t)); };
    auto srv = [&](ID3D11Texture2D* t, DXGI_FORMAT f, ComPtr<ID3D11ShaderResourceView>& v) { CD3D11_SHADER_RESOURCE_VIEW_DESC d(D3D11_SRV_DIMENSION_TEXTURE2D, f, 0, 1); v.Reset(); return SUCCEEDED(dev->CreateShaderResourceView(t, &d, &v)); };
    auto uav = [&](ID3D11Texture2D* t, DXGI_FORMAT f, ComPtr<ID3D11UnorderedAccessView>& v) { CD3D11_UNORDERED_ACCESS_VIEW_DESC d(D3D11_UAV_DIMENSION_TEXTURE2D, f); v.Reset(); return SUCCEEDED(dev->CreateUnorderedAccessView(t, &d, &v)); };
    const UINT both = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS; ComPtr<ID3D11Texture2D> s, b;
    if (!tex(w, h, DXGI_FORMAT_R8G8B8A8_TYPELESS, D3D11_BIND_SHADER_RESOURCE, g_pic.in) || !srv(g_pic.in.Get(), DXGI_FORMAT_R8G8B8A8_UNORM_SRGB, g_pic.inV) ||
        !tex(w, h, DXGI_FORMAT_R8G8B8A8_TYPELESS, D3D11_BIND_UNORDERED_ACCESS, g_pic.out) || !uav(g_pic.out.Get(), DXGI_FORMAT_R8G8B8A8_UNORM, g_pic.outV) ||
        !tex((w + 7) / 8, (h + 7) / 8, DXGI_FORMAT_R16_FLOAT, both, s) || !srv(s.Get(), DXGI_FORMAT_R16_FLOAT, g_pic.smallV) || !uav(s.Get(), DXGI_FORMAT_R16_FLOAT, g_pic.smallU) ||
        !tex((w + 31) / 32, (h + 31) / 32, DXGI_FORMAT_R16_FLOAT, both, b) || !srv(b.Get(), DXGI_FORMAT_R16_FLOAT, g_pic.blurV) || !uav(b.Get(), DXGI_FORMAT_R16_FLOAT, g_pic.blurU)) return false;
    g_pic.w = w; g_pic.h = h;
    return true;
}

static void picApply(ID3D11Texture2D* img, UINT w, UINT h) {
    float k = g_pic.active ? g_pic.strength : 0;
    float cl = std::min(1.f, g_pic.clarity * k), sh = std::min(1.f, g_pic.sharp * k), hi = std::min(1.f, g_pic.high * k), wh = std::min(1.f, g_pic.white * k), wa = std::clamp(g_pic.warm * k, -1.f, 1.f);
    if (cl == 0 && sh == 0 && hi == 0 && wh == 0 && wa == 0) return;
    ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> c; img->GetDevice(&dev); dev->GetImmediateContext(&c);
    if (!picMake(dev.Get(), w, h)) { g_pic.broken = true; Log("PICTURE off: could not set up"); return; }
    // keep DCS's compute state
    ComPtr<ID3D11ComputeShader> oS; ID3D11ClassInstance* oI[256]{}; UINT nI = 256; ID3D11ShaderResourceView* oV[2]{}; ID3D11UnorderedAccessView* oU = nullptr; ComPtr<ID3D11Buffer> oB; ComPtr<ID3D11SamplerState> oP;
    c->CSGetShader(&oS, oI, &nI); c->CSGetShaderResources(0, 2, oV); c->CSGetUnorderedAccessViews(0, 1, &oU); c->CSGetConstantBuffers(0, 1, &oB); c->CSGetSamplers(0, 1, &oP);

    float v[12] = {(float)w, (float)h, (float)((w + 31) / 32), (float)((h + 31) / 32), cl, sh, hi, wh, 1 + 0.10f * wa, 1, 1 - 0.12f * wa, 0};
    c->UpdateSubresource(g_pic.cb.Get(), 0, nullptr, v, 0, 0);
    c->CopySubresourceRegion(g_pic.in.Get(), 0, 0, 0, 0, img, 0, nullptr);
    ID3D11ShaderResourceView* none[2]{}; ID3D11UnorderedAccessView* noU = nullptr;
    auto pass = [&](ID3D11ComputeShader* s, ID3D11ShaderResourceView* b, ID3D11UnorderedAccessView* o, UINT pw, UINT ph) {
        ID3D11ShaderResourceView* t[2] = {g_pic.inV.Get(), b};
        c->CSSetShaderResources(0, 2, none); c->CSSetUnorderedAccessViews(0, 1, &o, nullptr); c->CSSetShaderResources(0, 2, t); c->CSSetShader(s, nullptr, 0); c->Dispatch((pw + 7) / 8, (ph + 7) / 8, 1);
        c->CSSetUnorderedAccessViews(0, 1, &noU, nullptr);
    };
    c->CSSetConstantBuffers(0, 1, g_pic.cb.GetAddressOf()); c->CSSetSamplers(0, 1, g_pic.clampS.GetAddressOf());
    if (cl > 0) { pass(g_pic.down8.Get(), nullptr, g_pic.smallU.Get(), (w + 7) / 8, (h + 7) / 8); pass(g_pic.down4.Get(), g_pic.smallV.Get(), g_pic.blurU.Get(), (w + 31) / 32, (h + 31) / 32); }
    pass(g_pic.main.Get(), g_pic.blurV.Get(), g_pic.outV.Get(), w, h);
    c->CopySubresourceRegion(img, 0, 0, 0, 0, g_pic.out.Get(), 0, nullptr);

    c->CSSetShaderResources(0, 2, none); UINT keep = ~0u; c->CSSetUnorderedAccessViews(0, 1, &oU, &keep); c->CSSetShaderResources(0, 2, oV); c->CSSetConstantBuffers(0, 1, oB.GetAddressOf()); c->CSSetSamplers(0, 1, oP.GetAddressOf());
    c->CSSetShader(oS.Get(), oI, nI);
    for (UINT i = 0; i < nI; i++) if (oI[i]) oI[i]->Release();
    for (auto* p : oV) if (p) p->Release();
    if (oU) oU->Release();
}

static XrResult XRAPI_CALL my_xrCreateSwapchain(XrSession s, const XrSwapchainCreateInfo* i, XrSwapchain* o) {
    XrResult r = nextCreateSwapchain(s, i, o);
    if (XR_FAILED(r) || !i || !o) return r;
    std::lock_guard<std::mutex> l(g_pic.mx);
    auto& c = g_pic.chains[*o]; c = {}; c.w = i->width; c.h = i->height;
    bool eye = i->width >= 1000 && i->height >= 1000 && (i->usageFlags & XR_SWAPCHAIN_USAGE_COLOR_ATTACHMENT_BIT);
    c.use = eye && (i->format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB || i->format == DXGI_FORMAT_R8G8B8A8_UNORM) && i->sampleCount == 1 && i->arraySize == 1 && i->faceCount == 1 && i->mipCount == 1;
    if (eye) Log("PICTURE %ux%u format %lld: %s", i->width, i->height, (long long)i->format, c.use ? "filtered" : "left alone, not a kind this knows");
    uint32_t n = 0;
    if (c.use && XR_SUCCEEDED(nextEnumerateSwapchainImages(*o, 0, &n, nullptr)) && n) {
        std::vector<XrSwapchainImageD3D11KHR> im(n, {XR_TYPE_SWAPCHAIN_IMAGE_D3D11_KHR});
        if (XR_SUCCEEDED(nextEnumerateSwapchainImages(*o, n, &n, (XrSwapchainImageBaseHeader*)im.data()))) for (auto& x : im) c.img.push_back(x.texture);
    }
    if (c.img.empty()) c.use = false;
    if (c.use && g_pic.first == XR_NULL_HANDLE) g_pic.first = *o;
    return r;
}
static XrResult XRAPI_CALL my_xrDestroySwapchain(XrSwapchain s) {
    { std::lock_guard<std::mutex> l(g_pic.mx); g_pic.chains.erase(s); if (g_pic.first == s) { g_pic.first = XR_NULL_HANDLE; for (auto& c : g_pic.chains) if (c.second.use) { g_pic.first = c.first; break; } } }
    return nextDestroySwapchain(s);
}
static XrResult XRAPI_CALL my_xrAcquireSwapchainImage(XrSwapchain s, const XrSwapchainImageAcquireInfo* i, uint32_t* n) {
    XrResult r = nextAcquire(s, i, n);
    if (XR_SUCCEEDED(r) && n) { std::lock_guard<std::mutex> l(g_pic.mx); auto c = g_pic.chains.find(s); if (c != g_pic.chains.end() && c->second.use) c->second.held.push_back(*n); }
    return r;
}
static XrResult XRAPI_CALL my_xrReleaseSwapchainImage(XrSwapchain s, const XrSwapchainImageReleaseInfo* i) {
    {
        std::lock_guard<std::mutex> l(g_pic.mx); auto c = g_pic.chains.find(s);
        if (c != g_pic.chains.end() && c->second.use && !c->second.held.empty()) {
            uint32_t n = c->second.held.front(); c->second.held.pop_front();
            if (s == g_pic.first) picControls();
            if (!g_pic.broken && n < c->second.img.size()) picApply(c->second.img[n], c->second.w, c->second.h);
        }
    }
    return nextRelease(s, i);
}
static void picStop() {
    std::lock_guard<std::mutex> l(g_pic.mx);
    g_pic.chains.clear(); g_pic.first = XR_NULL_HANDLE; g_pic.w = g_pic.h = 0; g_pic.broken = false; g_pic.stamp = {};
    g_pic.in.Reset(); g_pic.out.Reset(); g_pic.inV.Reset(); g_pic.smallV.Reset(); g_pic.blurV.Reset(); g_pic.outV.Reset(); g_pic.smallU.Reset(); g_pic.blurU.Reset();
    g_pic.down8.Reset(); g_pic.down4.Reset(); g_pic.main.Reset(); g_pic.clampS.Reset(); g_pic.cb.Reset();
}

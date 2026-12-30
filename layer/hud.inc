// ---- HUD and helmet lines of the F/A-18C and A-10C in another colour and width ----
// DCS draws them with two small shaders (gsLine shapes a line, psLine colours it, both in MaterialFactory/ils151.hlsl). When DCS
// creates those, this gives it our own that do the same, except for lines in the HUD's exact green {1, 255, 2}. Nothing runs per frame,
// no file or script of DCS changes, and a shader that is not exactly as expected is left alone.
struct Hud {
    std::atomic<bool> on{false};
    std::atomic<int> lines{0}, flats{0}, shapes{0}, texts{0}, pictures{0}, odd{0}, seen{0}, linked{0}, named{0};
    float rgb[3]{60, 245, 180}, width = 0.42f, bright = 1;
    std::mutex mx;
};
static Hud& g_hud = *new Hud;                          // never destroyed: DCS may create shaders until the end
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreatePS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11PixelShader**);
static std::atomic<PFN_CreatePS> nextCreatePS{nullptr};
typedef HRESULT(STDMETHODCALLTYPE* PFN_CreateGS)(ID3D11Device*, const void*, SIZE_T, ID3D11ClassLinkage*, ID3D11GeometryShader**);
static std::atomic<PFN_CreateGS> nextCreateGS{nullptr};
static void** g_hudTable;
#ifdef HUD_FLAT                                        // built for the flat screen (flat.cpp): in VR the layer does this
static bool hudOn() { return g_hud.on && !GetModuleHandleW(L"gazeradio.dll"); }
#else
static bool hudOn() { return g_hud.on; }
#endif

static const char kHudShader[] = R"(
cbuffer G : register(CB) { float4 BlendColor : packoffset(COLOR_AT);
#ifdef TEXT
    float Power : packoffset(POWER_AT);
#elif !defined(AREA)
    float2 lineParams : packoffset(PARAMS_AT);        // width of the solid core, and of the soft edge on either side
#endif
#ifdef LINE
    float Power : packoffset(POWER_AT);
#endif
};
bool ours() { float3 c = BlendColor.rgb; return c.r > 0 && c.b > c.r && c.b < 0.03 * c.g; } // the HUD's green has a trace of red and blue
#ifdef LINE
struct V { float4 pos : SV_POSITION0; float4 projPos : TEXCOORD0; float3 wPos : TEXCOORD1; float2 uv : TEXCOORD2; };
float4 main(V i) : SV_TARGET0 {
    float x = distance(i.uv, 0.5) * 2, a = max(0, 1 - x);
    float2 dx = ddx(i.uv), dy = ddy(i.uv);
    float3 c = BlendColor.rgb;
    if (ours()) {                                      // x: 0 in the middle of the line, 1 where DCS's soft edge ends
        c = c.g * TINT;
        float px = max(2 * sqrt(max(dx.x * dx.x + dy.x * dy.x, dx.y * dx.y + dy.y * dy.y)), 1e-4); // one pixel
        float e = max(WIDTH * (lineParams.x + lineParams.y) / (lineParams.x + 2 * lineParams.y), 0.3 * px);
        a = saturate((e - x) / px + 0.5) - saturate((-e - x) / px + 0.5); // how much of the pixel the line covers
    }
    return float4(c / pow(0.99, Power), a * BlendColor.a);
}
#elif defined(SHAPE)
cbuffer P : register(VB) { float4x4 gViewInv : packoffset(VIEW_AT); float4x4 gProj : packoffset(PROJ_AT); };
struct V { float4 pos : SV_POSITION0; float4 projPos : TEXCOORD0; float3 wPos : TEXCOORD1; float2 uv : TEXCOORD2; };
[maxvertexcount(24)]
void main(line float4 v[2] : POSITION0, inout TriangleStream<V> s) {
    float2 dir = normalize(v[1].xy - v[0].xy);
    float w = lineParams.x * 0.5, p = lineParams.y, r = w + p, cap = p;
    float4 at = float4(r, w, -w, -r), t = float4(1, 0.5, 0.5, 0);
    float2 u = float2(0, 1);
    if (ours()) {                                      // the same line, but uv grows evenly from its middle, with room for a thin line's edge
        cap = 2 * r; at = float4(cap, w, -w, -cap); t = 0.5 + at / cap; u = float2(-0.5, 1.5);
    }
    V o;
    [unroll] for (int strip = 0; strip < 3; strip++) { // start cap, line, end cap
        [unroll] for (int i = 0; i < 4; i++) [unroll] for (int k = 0; k < 2; k++) {
            float along = strip == 0 && k == 0 ? -cap : strip == 2 && k == 1 ? cap : 0;
            float4 q = v[strip == 0 ? 0 : strip == 2 ? 1 : k];
            o.uv = float2(strip == 0 && k == 0 ? u.x : strip == 2 && k == 1 ? u.y : 0.5, t[i]);
            float4 e = float4(q.xy + along * dir + at[i] * float2(-dir.y, dir.x), q.z, 1);
            o.pos = o.projPos = mul(e, gProj);
            o.wPos = mul(e, gViewInv).xyz;
            s.Append(o);
        }
        s.RestartStrip();
    }
}
#elif defined(TEXT)
// The A-10C's HUD and helmet are pictures of letters and symbols. The layer marks those pictures (see hogPicture), as the CDU,
// the radar warning display and others share their green.
cbuffer P : register(VB) { float bias : packoffset(BIAS_AT); };
SamplerState S : register(SAMPLER);
struct V { float4 pos : SV_POSITION0; float3 uv : TEXCOORD0; };
#ifdef ARRAY
Texture2DArray T : register(TEXTURE);
#define UV i.uv
#else
Texture2D T : register(TEXTURE);
#define UV i.uv.xy
#endif
#ifdef ALPHA
float4 main(V i) : SV_TARGET0 {
#else
float4 main(V i, out float4 mask : SV_TARGET1) : SV_TARGET0 {
    mask = float4(1, 0, 0, 1);
#endif
    float4 t = T.SampleBias(S, UV, bias);
    float3 c = BlendColor.rgb;
    if (all(abs(t.rgb - float3(1, 1, 253 / 255.0)) < 0.002)) {
        t.rgb = 1;
        if (max(c.r, c.b) < 0.02 * c.g) c = c.g * TINT;
    }
#ifdef ALPHA
    clip(t.a - 0.02);
#else
#ifdef SRGB
    t.rgb = pow(abs(t.rgb), 2.2);
#endif
    c *= pow(abs(t.rgb), Power);
#endif
    return float4(c / pow(0.99, Power), t.a * BlendColor.a);
}
#else
float4 main() : SV_TARGET0 { return float4(ours() ? BlendColor.g * TINT : BlendColor.rgb, BlendColor.a); }
#endif
)";

// where DCS keeps what the shaders need
struct HudAt { UINT cb = 0, color = ~0u, power = ~0u, params = ~0u, viewCb = 0, view = ~0u, proj = ~0u, tex = 0, samp = 0, bias = ~0u; bool arr = false, srgb = false, alpha = false; };

// 1 = the line shader, 2 = the one for plain areas, 0 = any other. Finds where DCS keeps the colour.
static int hudKind(const void* code, SIZE_T len, HudAt& at) {
    if (len < 64 || len > 8192) return 0;
    const char* b = (const char*)code; static const char key[] = "BlendColor";
    if (std::search(b, b + len, key, key + sizeof key - 1) == b + len) return 0;
    g_hud.named++;
    ComPtr<ID3D11ShaderReflection> r; D3D11_SHADER_DESC d;
    if (FAILED(D3DReflect(code, len, IID_PPV_ARGS(&r))) || FAILED(r->GetDesc(&d))) return 0;
    if (d.ConstantBuffers != 1 || d.BoundResources != 1 || d.OutputParameters != 1 || D3D11_SHVER_GET_TYPE(d.Version) != D3D11_SHVER_PIXEL_SHADER) return 0;
    D3D11_SHADER_INPUT_BIND_DESC bind; D3D11_SHADER_BUFFER_DESC bd; auto* g = r->GetConstantBufferByIndex(0);
    if (FAILED(r->GetResourceBindingDesc(0, &bind)) || bind.Type != D3D_SIT_CBUFFER || FAILED(g->GetDesc(&bd))) return 0;
    at.cb = bind.BindPoint; int used = 0;
    for (UINT i = 0; i < bd.Variables; i++) {
        D3D11_SHADER_VARIABLE_DESC v; if (FAILED(g->GetVariableByIndex(i)->GetDesc(&v))) return 0;
        if (!strcmp(v.Name, "lineParams") && v.Size == 8 && v.StartOffset % 4 == 0 && v.StartOffset % 16 <= 8) at.params = v.StartOffset;
        if (!(v.uFlags & D3D_SVF_USED)) continue;
        used++;
        if (!strcmp(v.Name, "BlendColor") && v.Size == 16 && v.StartOffset % 16 == 0) at.color = v.StartOffset;
        else if (!strcmp(v.Name, "Power") && v.Size == 4 && v.StartOffset % 4 == 0) at.power = v.StartOffset;
        else return 0;
    }
    if (at.color == ~0u) return 0;
    if (used == 1 && d.InputParameters == 0 && d.InstructionCount == 2) return 2;
    if (used != 2 || at.power == ~0u || at.params == ~0u || d.InputParameters != 4) return 0;
    static const struct { const char* name; UINT index; BYTE mask; } want[] = {{"SV_POSITION", 0, 15}, {"TEXCOORD", 0, 15}, {"TEXCOORD", 1, 7}, {"TEXCOORD", 2, 3}};
    for (UINT i = 0; i < 4; i++) {
        D3D11_SIGNATURE_PARAMETER_DESC p;
        if (FAILED(r->GetInputParameterDesc(i, &p)) || _stricmp(p.SemanticName, want[i].name) || p.SemanticIndex != want[i].index || p.Mask != want[i].mask || p.Register != i || (p.ReadWriteMask != 0) != (i == 3)) return 0;
    }
    if (d.InstructionCount != 10 || d.TempRegisterCount != 1) { g_hud.odd++; return 0; } // the right one, but DCS has changed it
    return 1;
}

// 4 = one of those for pictures of letters and symbols
static int hudText(const void* code, SIZE_T len, HudAt& at) {
    if (len < 64 || len > 8192) return 0;
    const char* b = (const char*)code; static const char key[] = "gMipLevelBias", key2[] = "BlendColor";
    if (std::search(b, b + len, key, key + sizeof key - 1) == b + len || std::search(b, b + len, key2, key2 + sizeof key2 - 1) == b + len) return 0;
    ComPtr<ID3D11ShaderReflection> r; D3D11_SHADER_DESC d;
    if (FAILED(D3DReflect(code, len, IID_PPV_ARGS(&r))) || FAILED(r->GetDesc(&d)) || D3D11_SHVER_GET_TYPE(d.Version) != D3D11_SHVER_PIXEL_SHADER) return 0;
    if (d.ConstantBuffers != 2 || d.BoundResources != 4 || d.InputParameters != 2 || d.OutputParameters < 1 || d.OutputParameters > 2 || d.TempRegisterCount != 1) return 0;
    at.alpha = d.OutputParameters == 1; at.srgb = d.InstructionCount == 12;
    if (d.InstructionCount != (at.alpha ? 9u : at.srgb ? 12u : 11u)) return 0; // 10 is the one for the menus' letters
    int used = 0;
    for (UINT i = 0; i < 4; i++) {
        D3D11_SHADER_INPUT_BIND_DESC bind; D3D11_SHADER_BUFFER_DESC bd; if (FAILED(r->GetResourceBindingDesc(i, &bind)) || bind.BindCount != 1) return 0;
        if (bind.Type == D3D_SIT_SAMPLER) { at.samp = bind.BindPoint; continue; }
        if (bind.Type == D3D_SIT_TEXTURE) {
            if (bind.Dimension != D3D_SRV_DIMENSION_TEXTURE2D && bind.Dimension != D3D_SRV_DIMENSION_TEXTURE2DARRAY) return 0;
            at.tex = bind.BindPoint; at.arr = bind.Dimension == D3D_SRV_DIMENSION_TEXTURE2DARRAY; continue;
        }
        if (bind.Type != D3D_SIT_CBUFFER) return 0;
        auto* g = r->GetConstantBufferByName(bind.Name); if (FAILED(g->GetDesc(&bd))) return 0;
        for (UINT k = 0; k < bd.Variables; k++) {
            D3D11_SHADER_VARIABLE_DESC v; if (FAILED(g->GetVariableByIndex(k)->GetDesc(&v))) return 0;
            if (!(v.uFlags & D3D_SVF_USED)) continue;
            used++;
            if (!strcmp(v.Name, "BlendColor") && v.Size == 16 && v.StartOffset % 16 == 0) { at.color = v.StartOffset; at.cb = bind.BindPoint; }
            else if (!strcmp(v.Name, "Power") && v.Size == 4 && v.StartOffset % 4 == 0) at.power = v.StartOffset;
            else if (!strcmp(v.Name, "gMipLevelBias") && v.Size == 4 && v.StartOffset % 4 == 0) { at.bias = v.StartOffset; at.viewCb = bind.BindPoint; }
            else return 0;
        }
    }
    if (used != 3 || at.color == ~0u || at.power == ~0u || at.bias == ~0u) return 0;
    D3D11_SIGNATURE_PARAMETER_DESC p;
    if (FAILED(r->GetInputParameterDesc(1, &p)) || _stricmp(p.SemanticName, "TEXCOORD") || p.SemanticIndex || p.Mask != 7 || p.Register != 1) return 0;
    return 4;
}

// 3 = the shader that shapes lines
static int hudShape(const void* code, SIZE_T len, HudAt& at) {
    if (len < 64 || len > 65536) return 0;
    const char* b = (const char*)code; static const char key[] = "lineParams";
    if (std::search(b, b + len, key, key + sizeof key - 1) == b + len) return 0;
    ComPtr<ID3D11ShaderReflection> r; D3D11_SHADER_DESC d;
    if (FAILED(D3DReflect(code, len, IID_PPV_ARGS(&r))) || FAILED(r->GetDesc(&d)) || D3D11_SHVER_GET_TYPE(d.Version) != D3D11_SHVER_GEOMETRY_SHADER) return 0;
    if (d.ConstantBuffers != 2 || d.BoundResources != 2 || d.InputParameters != 1 || d.OutputParameters != 4) return 0;
    bool params = false;
    for (UINT i = 0; i < 2; i++) {
        D3D11_SHADER_INPUT_BIND_DESC bind; D3D11_SHADER_BUFFER_DESC bd; if (FAILED(r->GetResourceBindingDesc(i, &bind)) || bind.Type != D3D_SIT_CBUFFER) return 0;
        auto* g = r->GetConstantBufferByName(bind.Name); if (FAILED(g->GetDesc(&bd))) return 0;
        for (UINT k = 0; k < bd.Variables; k++) {
            D3D11_SHADER_VARIABLE_DESC v; if (FAILED(g->GetVariableByIndex(k)->GetDesc(&v))) return 0;
            bool used = v.uFlags & D3D_SVF_USED;
            if (!strcmp(v.Name, "BlendColor") && v.Size == 16 && v.StartOffset % 16 == 0) { at.color = v.StartOffset; at.cb = bind.BindPoint; if (used) return 0; }
            else if (!used) continue;
            else if (!strcmp(v.Name, "lineParams") && v.Size == 8 && v.StartOffset % 4 == 0 && v.StartOffset % 16 <= 8) { at.params = v.StartOffset; params = true; }
            else if (!strcmp(v.Name, "gViewInv") && v.Size == 64 && v.StartOffset % 16 == 0) { at.view = v.StartOffset; at.viewCb = bind.BindPoint; }
            else if (!strcmp(v.Name, "gProj") && v.Size == 64 && v.StartOffset % 16 == 0) at.proj = v.StartOffset;
            else return 0;
        }
    }
    if (!params || at.color == ~0u || at.view == ~0u || at.proj == ~0u) return 0;
    static const struct { const char* name; UINT index; BYTE mask; } want[] = {{"SV_POSITION", 0, 15}, {"TEXCOORD", 0, 15}, {"TEXCOORD", 1, 7}, {"TEXCOORD", 2, 3}};
    for (UINT i = 0; i < 4; i++) {
        D3D11_SIGNATURE_PARAMETER_DESC p;
        if (FAILED(r->GetOutputParameterDesc(i, &p)) || _stricmp(p.SemanticName, want[i].name) || p.SemanticIndex != want[i].index || p.Mask != want[i].mask || p.Register != i) return 0;
    }
    D3D11_SIGNATURE_PARAMETER_DESC in;
    if (FAILED(r->GetInputParameterDesc(0, &in)) || _stricmp(in.SemanticName, "POSITION") || in.SemanticIndex || in.Mask != 15) return 0;
    if (d.InputPrimitive != D3D_PRIMITIVE_LINE || d.GSOutputTopology != D3D_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP || d.GSMaxOutputVertexCount != 24 || d.InstructionCount != 482) { g_hud.odd++; return 0; }
    return 3;
}

static bool hudShader(int kind, const HudAt& at, ComPtr<ID3DBlob>& out) {
    auto lin = [](float v) { v = v / 255; return v <= 0.04045f ? v / 12.92f : powf((v + 0.055f) / 1.055f, 2.4f); };
    char cb[16], vb[16], color[16], power[16], params[16], view[16], proj[16], tint[96], width[24], tex[16], samp[16], bias[16];
    auto where = [](char (&o)[16], UINT off, bool part) { if (off == ~0u) strcpy_s(o, "c0"); else if (part) snprintf(o, 16, "c%u.%c", off / 16, "xyzw"[off / 4 % 4]); else snprintf(o, 16, "c%u", off / 16); };
    snprintf(cb, 16, "b%u", at.cb); snprintf(vb, 16, "b%u", at.viewCb); where(color, at.color, false); where(power, at.power, true); where(params, at.params, true); where(view, at.view, false); where(proj, at.proj, false);
    snprintf(tint, 96, "float3(%.5f,%.5f,%.5f)", lin(g_hud.rgb[0]) * g_hud.bright, lin(g_hud.rgb[1]) * g_hud.bright, lin(g_hud.rgb[2]) * g_hud.bright);
    snprintf(width, 24, "%.4f", g_hud.width); snprintf(tex, 16, "t%u", at.tex); snprintf(samp, 16, "s%u", at.samp); where(bias, at.bias, true);
    D3D_SHADER_MACRO m[] = {{"CB", cb}, {"COLOR_AT", color}, {"TINT", tint}, {"WIDTH", width}, {"POWER_AT", power}, {"PARAMS_AT", params}, {"VB", vb}, {"VIEW_AT", view}, {"PROJ_AT", proj},
                            {"TEXTURE", tex}, {"SAMPLER", samp}, {"BIAS_AT", bias}, {at.arr ? "ARRAY" : "FLAT", "1"}, {at.srgb ? "SRGB" : "PLAIN", "1"}, {at.alpha ? "ALPHA" : "COLOURS", "1"},
                            {kind == 1 ? "LINE" : kind == 2 ? "AREA" : kind == 3 ? "SHAPE" : "TEXT", "1"}, {nullptr, nullptr}};
    ComPtr<ID3DBlob> err;
    if (SUCCEEDED(D3DCompile(kHudShader, sizeof kHudShader - 1, "hud", m, nullptr, "main", kind == 1 ? "ps_5_0" : kind == 3 ? "gs_4_0" : "ps_4_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err))) return true;
    Log("HUD shader: %s", err ? (const char*)err->GetBufferPointer() : "failed");
    return false;
}

static HRESULT STDMETHODCALLTYPE my_CreatePS(ID3D11Device* dev, const void* code, SIZE_T len, ID3D11ClassLinkage* link, ID3D11PixelShader** out) {
    if (hudOn()) { g_hud.seen++; if (link) g_hud.linked++; }
    if (hudOn() && code && out) {                     // DCS's effects library may pass a linkage even to shaders that have nothing to link
        HudAt at; int kind = hudKind(code, len, at);
        if (!kind) { at = {}; kind = hudText(code, len, at); }
        if (kind) {
            ComPtr<ID3DBlob> b; std::lock_guard<std::mutex> l(g_hud.mx);
            if (hudShader(kind, at, b) && SUCCEEDED(nextCreatePS.load()(dev, b->GetBufferPointer(), b->GetBufferSize(), link, out))) {
                Log("HUD %s shader replaced", kind == 1 ? "line" : kind == 2 ? "area" : "picture"); (kind == 1 ? g_hud.lines : kind == 2 ? g_hud.flats : g_hud.texts)++;
                return S_OK;
            }
        }
    }
    return nextCreatePS.load()(dev, code, len, link, out);
}

static HRESULT STDMETHODCALLTYPE my_CreateGS(ID3D11Device* dev, const void* code, SIZE_T len, ID3D11ClassLinkage* link, ID3D11GeometryShader** out) {
    HudAt at;
    if (hudOn() && code && out && hudShape(code, len, at)) {
        ComPtr<ID3DBlob> b; std::lock_guard<std::mutex> l(g_hud.mx);
        if (hudShader(3, at, b) && SUCCEEDED(nextCreateGS.load()(dev, b->GetBufferPointer(), b->GetBufferSize(), link, out))) { Log("HUD line shape replaced"); g_hud.shapes++; return S_OK; }
    }
    return nextCreateGS.load()(dev, code, len, link, out);
}

// Called before DCS makes its own device, so that no shader is missed: all devices share one table of functions.
// The software device is only there to find that table; a real one would start the graphics driver, which took 10 s in DCS.
static void hudStart() {
    std::wstring ini = dllDir() + L"gazeradio.ini";
#ifdef HUD_FLAT
    if (g_hudTable) return;                            // having this file there is the switch
#else
    if (g_hudTable || GetPrivateProfileIntW(L"hud", L"enabled", 0, ini.c_str()) != 1) return;
#endif
    auto num = [&](const wchar_t* k, float d, float lo, float hi) {
        wchar_t b[64]{}, *e = nullptr; GetPrivateProfileStringW(L"hud", k, L"", b, 64, ini.c_str());
        float v = wcstof(b, &e); return e == b || !std::isfinite(v) ? d : std::clamp(v, lo, hi);
    };
    wchar_t c[64]{}; float t[3]; GetPrivateProfileStringW(L"hud", L"color", L"", c, 64, ini.c_str());
    if (swscanf_s(c, L"%f , %f , %f", t, t + 1, t + 2) == 3) for (int i = 0; i < 3; i++) if (std::isfinite(t[i])) g_hud.rgb[i] = std::clamp(t[i], 0.f, 255.f);
    g_hud.width = num(L"width", 0.42f, 0.25f, 1.3f); g_hud.bright = num(L"brightness", 1, 0.3f, 2);
    ComPtr<ID3D11Device> dev;
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, nullptr))) { Log("HUD off: no graphics device"); return; }
    HMODULE self;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&hudStart, &self)) { Log("HUD off: could not stay loaded"); return; }
    void** table = *(void***)dev.Get();                // 13 = CreateGeometryShader, 15 = CreatePixelShader
    nextCreatePS = (PFN_CreatePS)table[15]; g_hud.on = true;
    if (!swapEntry(table + 15, (void*)&my_CreatePS, table[15])) { g_hud.on = false; Log("HUD off: could not watch shaders"); return; }
    g_hudTable = table; nextCreateGS = (PFN_CreateGS)table[13];
    if (!swapEntry(table + 13, (void*)&my_CreateGS, table[13])) Log("HUD: could not watch line shapes, lines stay wider");
    if (!hookDevice(dev.Get())) Log("HUD: the A-10C stays as it is"); // from the start: with VR switched on but no headset, no session ever begins
    Log("HUD lines: colour %.0f,%.0f,%.0f, width %.2f, brightness %.2f", g_hud.rgb[0], g_hud.rgb[1], g_hud.rgb[2], g_hud.width, g_hud.bright);
}
static void hudCount(const char* when) {
    if (g_hudTable) Log("HUD %s: %d pixel shaders seen (%d linked), %d with a colour, replaced %d line, %d shape, %d area and %d picture shaders, %d A-10C pictures thinned%s", when, g_hud.seen.load(), g_hud.linked.load(), g_hud.named.load(), g_hud.lines.load(), g_hud.shapes.load(), g_hud.flats.load(), g_hud.texts.load(), g_hud.pictures.load(),
        g_hudTable[15] == (void*)&my_CreatePS ? "" : ", someone else has taken over the call");
}
static void hudReport(ID3D11Device* dev) {
    hudCount("at VR start");
    if (g_hudTable && dev && *(void***)dev != g_hudTable) Log("HUD: DCS made a different device, its shaders are not seen");
    if (g_hud.on && g_hud.odd) Log("HUD: DCS changed its line shader, left alone");
}

// ---- the A-10C's HUD and helmet pictures ----
// Recognised by a small level, so exactly these files. All are white with the shape in alpha. The copy DCS gets has thinner strokes and a
// blue of 253, which marks it for the shader above. The levels for a distance keep strokes at least as wide as those of the lines above.
struct HogPic { uint64_t hash; const char* name; float half; };         // half the width of its strokes, in pixels
static const HogPic kHogPics[] = {{0x6fcd6fbf8ccfd559, "HUD letters", 7.5f}, {0x260a36a42c63134b, "helmet letters", 7.5f}, {0x9ac5aadb48b7ef93, "HUD symbols", 2.25f},
                                  {0x980b06be019fbcde, "helmet symbols", 2.25f}, {0xdef8de0acc6a3307, "HUD dashes", 1.25f}};

// For each pixel: how deep it lies inside its shape, and half the width of the stroke there (never more than half; 0 = keep as it is).
static void hogDepth(const std::vector<uint8_t>& a, int w, int h, float half, std::vector<float>& depth, std::vector<float>& stroke) {
    depth.assign(a.size(), -1); stroke.assign(a.size(), 0);
    struct O { int x, y; float d; }; std::vector<O> discs; int R = (int)ceilf(half) + 2;
    for (int y = -R; y <= R; y++) for (int x = -R; x <= R; x++) discs.push_back({x, y, sqrtf(float(x * x + y * y))});
    std::sort(discs.begin(), discs.end(), [](const O& p, const O& q) { return p.d < q.d; });
    auto at = [&](int x, int y) { return x < 0 || y < 0 || x >= w || y >= h ? 255 : a[size_t(y) * w + x]; }; // a shape cut off by the border goes on
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (at(x, y)) {
        float d = half;
        for (auto& o : discs) { if (o.d - 0.5f >= d) break; int v = at(x + o.x, y + o.y); if (v < 255) d = std::min(d, o.d + v / 255.f - 0.5f); }
        depth[size_t(y) * w + x] = d;
    }
    // dots stay as they are: the gun's aiming point must not fade
    std::vector<uint8_t> dot(a.size()), seen(a.size()); std::vector<int> part;
    for (int i = 0; i < w * h; i++) if (a[i] && !seen[i]) {
        part.assign(1, i); seen[i] = 1; int x0 = w, x1 = 0, y0 = h, y1 = 0;
        for (size_t k = 0; k < part.size(); k++) {
            int px = part[k] % w, py = part[k] / w; x0 = std::min(x0, px); x1 = std::max(x1, px); y0 = std::min(y0, py); y1 = std::max(y1, py);
            for (int yy = std::max(0, py - 1); yy <= std::min(h - 1, py + 1); yy++) for (int xx = std::max(0, px - 1); xx <= std::min(w - 1, px + 1); xx++) { int n = yy * w + xx; if (a[n] && !seen[n]) { seen[n] = 1; part.push_back(n); } }
        }
        if (std::max(x1 - x0, y1 - y0) + 1 <= 3.2f * half) for (int n : part) dot[n] = 1;
    }
    for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) if (size_t i = size_t(y) * w + x; a[i] && !dot[i]) {
        float t = 0;                                   // the largest disc inside the shape that covers this pixel
        for (auto& o : discs) { if (t >= half) break; int xx = x + o.x, yy = y + o.y; if (xx < 0 || yy < 0 || xx >= w || yy >= h) continue; float d = depth[size_t(yy) * w + xx]; if (d > t && o.d <= d + 0.5f) t = d; }
        stroke[i] = t;
    }
}
static bool hogPicture(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) {
    if (!hudOn() || d.ArraySize != 1 || d.SampleDesc.Count != 1 || d.MipLevels < 1 || d.MipLevels > 11 || !(d.Width == 1024 || d.Width == 512) || !init[0].pSysMem) return false;
    uint64_t hash = smallHash(d, init); const HogPic* pic = nullptr; for (auto& p : kHogPics) if (p.hash == hash) pic = &p;
    if (!pic) return false;
    try {
        int w = d.Width, h = d.Height; std::vector<uint8_t> a(size_t(w) * h), own = a, thin = a; std::vector<float> depth, stroke;
        for (int y = 0; y < h; y++) for (int x = 0; x < w; x++) { // one of the files has 254 for solid
            int v = ((const uint8_t*)init[0].pSysMem)[size_t(y) * init[0].SysMemPitch + x * 4 + 3]; own[size_t(y) * w + x] = (uint8_t)v; a[size_t(y) * w + x] = (uint8_t)(v > 249 ? 255 : v < 6 ? 0 : v);
        }
        hogDepth(a, w, h, pic->half, depth, stroke);
        std::vector<std::vector<uint8_t>> px(d.MipLevels); std::vector<D3D11_SUBRESOURCE_DATA> in(d.MipLevels); float last = -1;
        for (UINT m = 0; m < d.MipLevels; m++) {
            float want = std::min(pic->half, std::max(std::min(g_hud.width, 1.f) * pic->half, 0.3f * (1 << m)));
            if (want != last) for (size_t i = 0; i < a.size(); i++) thin[i] = !stroke[i] || want >= stroke[i] ? own[i] : (uint8_t)(std::min(own[i] / 255.f, std::clamp(depth[i] - (stroke[i] - want) + 0.5f, 0.f, 1.f)) * 255 + 0.5f);
            last = want;
            int mw = std::max(1, w >> m), mh = std::max(1, h >> m); px[m].resize(size_t(mw) * mh * 4);
            for (int y = 0; y < mh; y++) for (int x = 0; x < mw; x++) {
                int x0 = x * w / mw, x1 = (x + 1) * w / mw, y0 = y * h / mh, y1 = (y + 1) * h / mh, sum = 0;
                for (int yy = y0; yy < y1; yy++) for (int xx = x0; xx < x1; xx++) sum += thin[size_t(yy) * w + xx];
                auto* p = &px[m][(size_t(y) * mw + x) * 4]; p[0] = p[1] = 255; p[2] = 253; p[3] = (uint8_t)(float(sum) / ((x1 - x0) * (y1 - y0)) + 0.5f);
            }
            in[m] = {px[m].data(), UINT(mw * 4), 0};
        }
        if (nextCreateTex.load()(dev, &d, in.data(), out) != S_OK) return false;
    } catch (const std::bad_alloc&) { return false; }
    g_hud.pictures++; Log("HUD A-10C %s thinned", pic->name);
    return true;
}

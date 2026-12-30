// Performance probe ([perf] enabled=1). Once a second it notes frame times, CPU, GPU and memory in
// perf\perf-*.csv, and lists every larger texture DCS creates or frees in perf\perf-*-textures.csv.
// Texture shrinker ([slim] level=1 or 2). Large read-only textures are created without their largest
// mip level, which saves three quarters of each. Those in keep_sharp.txt (the cockpit) stay as they are.
// Both sit on two D3D11 calls; without [slim] these are passed on unchanged.
#include <d3d11_1.h>
#include <dxgi1_4.h>
#include <psapi.h>
#include <tlhelp32.h>
#include <map>
#include <unordered_set>

struct Perf {
    struct Tex { char op; uint32_t id; double t; D3D11_TEXTURE2D_DESC d; uint64_t bytes, hash; bool init; DWORD thread; bool slim; };
    std::mutex mx;                                     // frames and texture events
    std::vector<float> gap; double waitMs = 0, ownMs = 0, subMs = 0; float pitch = 0, yaw = 0;
    std::vector<Tex> events; uint64_t liveBytes = 0, liveSaved = 0; uint32_t live = 0, liveSlim = 0, nextId = 0;
    uint32_t viewAll = 0, viewFull = 0, viewPart = 0;  // how DCS asks for mip levels
    Clock::time_point begun = Clock::now(), lastEnd{};
    std::atomic<DWORD> endThread{0}, waitThread{0}, mainThread{0};
    std::atomic<bool> on{false};
    std::thread worker; ComPtr<IDXGIAdapter3> adapter;
    std::atomic<float> speed{0}, agl{-1}, look{0};     // look = degrees above the horizon
    double now() const { return std::chrono::duration<double>(Clock::now() - begun).count(); }
};
static Perf& g_perf = *new Perf;                       // never destroyed: textures may outlive the session

// ---- textures ----
static uint32_t blockBytes(DXGI_FORMAT f, bool& bc) {  // bytes per 4x4 block or per pixel
    bc = (f >= DXGI_FORMAT_BC1_TYPELESS && f <= DXGI_FORMAT_BC5_SNORM) || (f >= DXGI_FORMAT_BC6H_TYPELESS && f <= DXGI_FORMAT_BC7_UNORM_SRGB);
    if (bc) return (f <= DXGI_FORMAT_BC1_UNORM_SRGB || (f >= DXGI_FORMAT_BC4_TYPELESS && f <= DXGI_FORMAT_BC4_SNORM)) ? 8 : 16;
    if (f <= DXGI_FORMAT_R32G32B32A32_SINT) return 16;
    if (f <= DXGI_FORMAT_R32G32B32_SINT) return 12;
    if (f <= DXGI_FORMAT_X32_TYPELESS_G8X24_UINT) return 8;
    if (f <= DXGI_FORMAT_X24_TYPELESS_G8_UINT) return 4;
    if (f <= DXGI_FORMAT_R16_SINT) return 2;
    if (f <= DXGI_FORMAT_A8_UNORM) return 1;
    return f == DXGI_FORMAT_B5G6R5_UNORM || f == DXGI_FORMAT_B5G5R5A1_UNORM ? 2 : 4;
}
static uint64_t mipBytes(const D3D11_TEXTURE2D_DESC& d, UINT m) {
    bool bc; uint32_t b = blockBytes(d.Format, bc);
    uint64_t w = std::max(1u, d.Width >> m), h = std::max(1u, d.Height >> m);
    return bc ? (w + 3) / 4 * ((h + 3) / 4) * b : w * h * b;
}
static const GUID kPerfTag = {0x6d1b7c52, 0x3f0e, 0x4c1d, {0x9a, 0x51, 0x7e, 0x20, 0xc4, 0x8b, 0x13, 0x66}};
struct PerfTag final : IUnknown {                      // D3D releases it when the texture is really gone
    std::atomic<ULONG> n{1}; uint32_t id; uint64_t bytes, saved;
    PerfTag(uint32_t i, uint64_t b, uint64_t s) : id(i), bytes(b), saved(s) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID r, void** o) override {
        if (!o) return E_POINTER;
        if (r != __uuidof(IUnknown)) { *o = nullptr; return E_NOINTERFACE; }
        *o = this; AddRef(); return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++n; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG k = --n;
        if (!k) {
            {
                std::lock_guard<std::mutex> l(g_perf.mx);
                g_perf.live--; g_perf.liveBytes -= bytes; g_perf.liveSaved -= saved; if (saved) g_perf.liveSlim--;
                if (g_perf.on) g_perf.events.push_back({'-', id, g_perf.now(), {}, bytes, 0, false, 0, false});
            }
            delete this;
        }
        return k;
    }
};
using PFN_CreateTex = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, const D3D11_TEXTURE2D_DESC*, const D3D11_SUBRESOURCE_DATA*, ID3D11Texture2D**);
using PFN_CreateView = HRESULT(STDMETHODCALLTYPE*)(ID3D11Device*, ID3D11Resource*, const D3D11_SHADER_RESOURCE_VIEW_DESC*, ID3D11ShaderResourceView**);
static std::atomic<PFN_CreateTex> nextCreateTex{nullptr};
static std::atomic<PFN_CreateView> nextCreateView{nullptr};
static void** g_perfTable;

// A small level, to recognise the file a texture came from. 0 = no level of 64 pixels or less.
static uint64_t smallHash(const D3D11_TEXTURE2D_DESC& d, const D3D11_SUBRESOURCE_DATA* init) {
    for (UINT m = 0; m < d.MipLevels; m++) {
        if (std::max(d.Width >> m, d.Height >> m) > 64) continue;
        bool bc; uint32_t b = blockBytes(d.Format, bc);
        UINT w = std::max(1u, d.Width >> m), h = std::max(1u, d.Height >> m), row = bc ? (w + 3) / 4 * b : w * b, rows = bc ? (h + 3) / 4 : h;
        if (!init[m].pSysMem) return 0;
        uint64_t hash = 14695981039346656037ull;
        for (UINT y = 0; y < rows; y++) { auto* p = (const uint8_t*)init[m].pSysMem + size_t(y) * init[m].SysMemPitch; for (UINT x = 0; x < row; x++) hash = (hash ^ p[x]) * 1099511628211ull; }
        return hash;
    }
    return 0;
}
static void noteTexture(ID3D11Texture2D* t, const D3D11_SUBRESOURCE_DATA* init, uint64_t saved) {
    D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
    uint64_t bytes = 0;
    for (UINT m = 0; m < d.MipLevels; m++) bytes += mipBytes(d, m);
    bytes *= uint64_t(d.ArraySize) * std::max(1u, d.SampleDesc.Count);
    if (bytes < 65536) return;
    uint64_t hash = init ? smallHash(d, init) : 0;
    uint32_t id;
    {
        std::lock_guard<std::mutex> l(g_perf.mx);
        id = ++g_perf.nextId; g_perf.live++; g_perf.liveBytes += bytes; g_perf.liveSaved += saved; if (saved) g_perf.liveSlim++;
        g_perf.events.push_back({'+', id, g_perf.now(), d, bytes, hash, init != nullptr, GetCurrentThreadId(), saved != 0});
    }
    auto* tag = new PerfTag(id, bytes, saved);
    t->SetPrivateDataInterface(kPerfTag, tag);
    tag->Release();                                    // now only the texture holds it
}

// ---- shrinker ----
struct Slim {
    std::atomic<UINT> from{0};                         // smallest size that is halved, 0 = off
    std::unordered_set<uint64_t> keep;                 // filled once, before from is set
    std::atomic<uint32_t> made{0}, kept{0}, failed{0}; std::atomic<uint64_t> saved{0};
};
static Slim& g_slim = *new Slim;
static const GUID kSlimTag = {0x2f7a90d4, 0x8c1b, 0x4e55, {0xb3, 0x0d, 0x61, 0x9e, 0x5a, 0x77, 0xc2, 0x18}};
static bool canHalve(const D3D11_TEXTURE2D_DESC& d) {  // read-only, compressed, every level present: nothing can write to it later
    UINT big = std::max(d.Width, d.Height), full = 0; while (big >> full) full++;
    bool bc; blockBytes(d.Format, bc);
    return big >= g_slim.from && d.Usage == D3D11_USAGE_IMMUTABLE && d.BindFlags == D3D11_BIND_SHADER_RESOURCE && !d.CPUAccessFlags && !d.MiscFlags &&
           d.ArraySize == 1 && d.SampleDesc.Count == 1 && bc && d.MipLevels == full && d.Width % 8 == 0 && d.Height % 8 == 0;
}
static bool createHalved(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) {
    if (g_slim.keep.count(smallHash(d, init))) { g_slim.kept++; return false; }
    D3D11_TEXTURE2D_DESC s = d; s.Width /= 2; s.Height /= 2; s.MipLevels--;
    ID3D11Texture2D* t = nullptr; const UINT one = 1;
    if (nextCreateTex.load()(dev, &s, init + 1, &t) != S_OK || !t) { g_slim.failed++; return false; }
    if (FAILED(t->SetPrivateData(kSlimTag, sizeof one, &one))) { t->Release(); g_slim.failed++; return false; } // views could not be corrected
    *out = t; g_slim.made++; g_slim.saved += mipBytes(d, 0);
    return true;
}
static bool hogPicture(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC& d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out); // hud.inc
static HRESULT STDMETHODCALLTYPE my_CreateTexture2D(ID3D11Device* dev, const D3D11_TEXTURE2D_DESC* d, const D3D11_SUBRESOURCE_DATA* init, ID3D11Texture2D** out) {
    if (d && init && out && d->Format == DXGI_FORMAT_R8G8B8A8_UNORM && d->Width <= 1024 && hogPicture(dev, *d, init, out)) {
        if (g_perf.on) noteTexture(*out, init, 0);
        return S_OK;
    }
    if (g_slim.from && d && init && out && canHalve(*d) && createHalved(dev, *d, init, out)) {
        if (g_perf.on) noteTexture(*out, init + 1, mipBytes(*d, 0));
        return S_OK;
    }
    HRESULT r = nextCreateTex.load()(dev, d, init, out);
    if (r == S_OK && out && *out && g_perf.on) noteTexture(*out, init, 0);
    return r;
}
static HRESULT STDMETHODCALLTYPE my_CreateSRV(ID3D11Device* dev, ID3D11Resource* res, const D3D11_SHADER_RESOURCE_VIEW_DESC* v, ID3D11ShaderResourceView** out) {
    D3D11_SHADER_RESOURCE_VIEW_DESC moved; UINT size = 0;
    if (v && res && g_slim.made && (v->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D || v->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) &&
        (res->GetPrivateData(kSlimTag, &size, nullptr), size)) {
        moved = *v;                                    // DCS still counts from the level that was left out
        UINT& top = v->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D ? moved.Texture2D.MostDetailedMip : moved.Texture2DArray.MostDetailedMip;
        UINT& n = v->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D ? moved.Texture2D.MipLevels : moved.Texture2DArray.MipLevels;
        if (top) top--; else if (n != ~0u && n > 1) n--;
        v = &moved;
    }
    HRESULT r = nextCreateView.load()(dev, res, v, out);
    if (r == S_OK && res && g_perf.on) {
        UINT top = 0, n = ~0u, tag = 0; bool tex = !v;
        if (v && v->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2D) { top = v->Texture2D.MostDetailedMip; n = v->Texture2D.MipLevels; tex = true; }
        if (v && v->ViewDimension == D3D11_SRV_DIMENSION_TEXTURE2DARRAY) { top = v->Texture2DArray.MostDetailedMip; n = v->Texture2DArray.MipLevels; tex = true; }
        D3D11_RESOURCE_DIMENSION dim; res->GetType(&dim);
        if (tex && dim == D3D11_RESOURCE_DIMENSION_TEXTURE2D && (res->GetPrivateData(kPerfTag, &tag, nullptr), tag)) {
            D3D11_TEXTURE2D_DESC d; static_cast<ID3D11Texture2D*>(res)->GetDesc(&d);
            std::lock_guard<std::mutex> l(g_perf.mx);
            (top == 0 && n == ~0u ? g_perf.viewAll : top == 0 && n == d.MipLevels ? g_perf.viewFull : g_perf.viewPart)++;
        }
    }
    return r;
}
static bool swapEntry(void** slot, void* want, void* expect) {
    DWORD old;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &old)) return false;
    bool ok = InterlockedCompareExchangePointer(slot, want, expect) == expect;
    VirtualProtect(slot, sizeof(void*), old, &old);
    return ok;
}

// ---- once a second ----
struct Nvml {
    HMODULE lib = nullptr; void* dev = nullptr;
    struct Util { unsigned gpu, mem; }; struct Mem { unsigned long long total, free, used; };
    int (*init)() = nullptr; int (*stop)() = nullptr; int (*byIndex)(unsigned, void**) = nullptr; int (*util)(void*, Util*) = nullptr; int (*mem)(void*, Mem*) = nullptr;
    int (*clock)(void*, int, unsigned*) = nullptr; int (*power)(void*, unsigned*) = nullptr; int (*why)(void*, unsigned long long*) = nullptr; int (*pcie)(void*, int, unsigned*) = nullptr;
    void open() {
        lib = LoadLibraryExW(L"nvml.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!lib) return;
        auto get = [&](const char* n, auto& f) { f = (std::remove_reference_t<decltype(f)>)GetProcAddress(lib, n); };
        get("nvmlInit_v2", init); get("nvmlShutdown", stop); get("nvmlDeviceGetHandleByIndex_v2", byIndex); get("nvmlDeviceGetUtilizationRates", util); get("nvmlDeviceGetMemoryInfo", mem);
        get("nvmlDeviceGetClockInfo", clock); get("nvmlDeviceGetPowerUsage", power); get("nvmlDeviceGetCurrentClocksThrottleReasons", why); get("nvmlDeviceGetPcieThroughput", pcie);
        if (!init || !stop || !byIndex || init()) { FreeLibrary(lib); lib = nullptr; return; }
        if (byIndex(0, &dev)) dev = nullptr;
    }
    void close() { if (lib) { stop(); FreeLibrary(lib); } lib = nullptr; dev = nullptr; }
};
static uint64_t cpuTime(HANDLE h, bool process) {
    FILETIME a, b, k, u;
    if (!(process ? GetProcessTimes(h, &a, &b, &k, &u) : GetThreadTimes(h, &a, &b, &k, &u))) return 0;
    return ((uint64_t(k.dwHighDateTime) << 32) | k.dwLowDateTime) + ((uint64_t(u.dwHighDateTime) << 32) | u.dwLowDateTime);
}
static void perfWorker(std::wstring base) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    FILE* f = _wfsopen((base + L".csv").c_str(), L"w", _SH_DENYNO); FILE* x = _wfsopen((base + L"-textures.csv").c_str(), L"w", _SH_DENYNO);
    if (!f || !x) { Log("PERF cannot write %ls", base.c_str()); if (f) fclose(f); if (x) fclose(x); g_perf.on = false; return; }
    fputs("time,t,frames,avg_ms,p95_ms,max_ms,wait_ms,own_ms,submit_ms,end_thread_pct,wait_thread_pct,main_thread_pct,top1,top2,top3,dcs_cores,gpu_pct,gpu_mem_pct,gpu_mhz,gpu_w,gpu_limits,"
          "vram_used_mb,vram_total_mb,dcs_vram_mb,dcs_vram_budget_mb,dcs_shared_mb,ram_free_mb,commit_free_mb,dcs_private_mb,read_mb,tex_live,tex_live_mb,tex_new,tex_new_mb,views_all,views_full,views_part,head_pitch,head_yaw,speed,agl,look,to_gpu_mb,from_gpu_mb,slim_live,slim_saved_mb\n", f);
    fputs("op,t,id,width,height,mips,array,format,samples,usage,bind,cpu,misc,bytes,init,hash,thread,slim\n", x);
    Nvml nv; nv.open(); Log("PERF recording to %ls (GPU counters %s)", base.c_str(), nv.dev ? "on" : "not available");
    HANDLE me = GetCurrentProcess();
    std::map<DWORD, uint64_t> last; std::map<DWORD, std::pair<HANDLE, uint64_t>> held; std::string top[3];
    uint64_t lastCpu = cpuTime(me, true); IO_COUNTERS io{}; GetProcessIoCounters(me, &io); uint64_t lastRead = io.ReadTransferCount;
    auto prev = Clock::now(), lastScan = Clock::time_point{};
    auto share = [&](DWORD id, double sec) -> double {
        if (!id) return -1;
        auto& h = held[id];
        if (!h.first) { h.first = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, id); h.second = h.first ? cpuTime(h.first, false) : 0; return -1; }
        uint64_t c = cpuTime(h.first, false); double p = (c - h.second) / 1e5 / sec; h.second = c; return p;
    };
    while (g_perf.on) {
        for (int i = 0; i < 20 && g_perf.on; i++) Sleep(50);
        auto t = Clock::now(); double sec = std::chrono::duration<double>(t - prev).count(); prev = t;
        std::vector<float> gap; std::vector<Perf::Tex> ev; double wait, own, sub; float pitch, yaw; uint64_t liveB, savedB; uint32_t live, slimN, va, vf, vp;
        {
            std::lock_guard<std::mutex> l(g_perf.mx);
            gap.swap(g_perf.gap); ev.swap(g_perf.events); wait = g_perf.waitMs; own = g_perf.ownMs; sub = g_perf.subMs; g_perf.waitMs = g_perf.ownMs = g_perf.subMs = 0;
            pitch = g_perf.pitch; yaw = g_perf.yaw; liveB = g_perf.liveBytes; live = g_perf.live; savedB = g_perf.liveSaved; slimN = g_perf.liveSlim; va = g_perf.viewAll; vf = g_perf.viewFull; vp = g_perf.viewPart;
        }
        uint64_t newB = 0; uint32_t newN = 0;
        for (auto& e : ev) {
            if (e.op == '-') { fprintf(x, "-,%.2f,%u\n", e.t, e.id); continue; }
            newB += e.bytes; newN++;
            fprintf(x, "+,%.2f,%u,%u,%u,%u,%u,%d,%u,%d,%u,%u,%u,%llu,%d,%016llx,%lu,%d\n", e.t, e.id, e.d.Width, e.d.Height, e.d.MipLevels, e.d.ArraySize, (int)e.d.Format, e.d.SampleDesc.Count,
                    (int)e.d.Usage, e.d.BindFlags, e.d.CPUAccessFlags, e.d.MiscFlags, (unsigned long long)e.bytes, e.init, (unsigned long long)e.hash, e.thread, e.slim);
        }
        if (!ev.empty()) fflush(x);
        if (t - lastScan > std::chrono::seconds(5)) {  // the busiest threads, whatever they do
            double span = lastScan == Clock::time_point{} ? 0 : std::chrono::duration<double>(t - lastScan).count(); lastScan = t;
            HANDLE sn = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0); THREADENTRY32 te{sizeof te};
            std::map<DWORD, uint64_t> cur; std::vector<std::pair<double, DWORD>> busy; DWORD pid = GetCurrentProcessId();
            if (sn != INVALID_HANDLE_VALUE) {
                for (BOOL k = Thread32First(sn, &te); k; k = Thread32Next(sn, &te)) if (te.th32OwnerProcessID == pid)
                    if (HANDLE h = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, te.th32ThreadID)) {
                        uint64_t c = cpuTime(h, false); CloseHandle(h); cur[te.th32ThreadID] = c; auto o = last.find(te.th32ThreadID);
                        if (span > 0) busy.push_back({(c - (o == last.end() ? 0 : std::min(o->second, c))) / 1e5 / span, te.th32ThreadID});
                    }
                CloseHandle(sn);
            }
            last.swap(cur); std::sort(busy.rbegin(), busy.rend());
            for (int i = 0; i < 3; i++) { char b[48]{}; if (i < (int)busy.size()) snprintf(b, sizeof b, "%lu:%.0f", busy[i].second, busy[i].first); top[i] = b; }
        }
        size_t n = gap.size(); double sum = 0; for (float g : gap) sum += g;
        std::sort(gap.begin(), gap.end()); double d = n ? (double)n : 1;
        uint64_t c = cpuTime(me, true); double cores = (c - lastCpu) / 1e7 / sec; lastCpu = c;
        GetProcessIoCounters(me, &io); double read = (io.ReadTransferCount - lastRead) / 1048576.0; lastRead = io.ReadTransferCount;
        Nvml::Util u{}; Nvml::Mem m{}; unsigned mhz = 0, mw = 0, fromGpu = 0, toGpu = 0; unsigned long long why = 0;
        if (nv.dev) { if (nv.util) nv.util(nv.dev, &u); if (nv.mem) nv.mem(nv.dev, &m); if (nv.clock) nv.clock(nv.dev, 0, &mhz); if (nv.power) nv.power(nv.dev, &mw); if (nv.why) nv.why(nv.dev, &why); if (nv.pcie) { nv.pcie(nv.dev, 0, &fromGpu); nv.pcie(nv.dev, 1, &toGpu); } } // KB/s over 20 ms
        DXGI_QUERY_VIDEO_MEMORY_INFO vl{}, vs{};
        if (g_perf.adapter) { g_perf.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &vl); g_perf.adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_NON_LOCAL, &vs); }
        MEMORYSTATUSEX ms{sizeof ms}; GlobalMemoryStatusEx(&ms);
        PROCESS_MEMORY_COUNTERS_EX pm{sizeof pm}; GetProcessMemoryInfo(me, (PROCESS_MEMORY_COUNTERS*)&pm, sizeof pm);
        SYSTEMTIME st; GetLocalTime(&st); const double MB = 1048576.0;
        fprintf(f, "%02d:%02d:%02d,%.1f,%zu,%.2f,%.2f,%.2f,%.2f,%.3f,%.3f,%.0f,%.0f,%.0f,%s,%s,%s,%.2f,%u,%u,%u,%.0f,%llx,", st.wHour, st.wMinute, st.wSecond, g_perf.now(), n, sum / d,
                n ? gap[std::min(n - 1, n * 95 / 100)] : 0.f, n ? gap.back() : 0.f, wait / d, own / d, sub / d, share(g_perf.endThread, sec), share(g_perf.waitThread, sec), share(g_perf.mainThread, sec),
                top[0].c_str(), top[1].c_str(), top[2].c_str(), cores, u.gpu, u.mem, mhz, mw / 1000.0, why);
        fprintf(f, "%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.1f,%u,%.0f,%u,%.1f,%u,%u,%u,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%.0f,%u,%.0f\n", m.used / MB, m.total / MB, vl.CurrentUsage / MB, vl.Budget / MB, vs.CurrentUsage / MB,
                ms.ullAvailPhys / MB, ms.ullAvailPageFile / MB, pm.PrivateUsage / MB, read, live, liveB / MB, newN, newB / MB, va, vf, vp, pitch, yaw, g_perf.speed.load(), g_perf.agl.load(), g_perf.look.load(), toGpu / 1024.0, fromGpu / 1024.0, slimN, savedB / MB);
        fflush(f);
    }
    for (auto& h : held) if (h.second.first) CloseHandle(h.second.first);
    nv.close(); fclose(f); fclose(x);
}

static bool hookDevice(ID3D11Device* dev) {
    void** t = *(void***)dev;                          // 5 = CreateTexture2D, 7 = CreateShaderResourceView
    if (g_perfTable) { if (g_perfTable != t) Log("TEX off: DCS made a different device"); return g_perfTable == t; }
    HMODULE self;                                      // DCS frees textures after closing VR, so this code must stay loaded
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_PIN | GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)&hookDevice, &self)) { Log("TEX off: could not stay loaded (%lu)", GetLastError()); return false; }
    nextCreateTex = (PFN_CreateTex)t[5]; nextCreateView = (PFN_CreateView)t[7];
    // views first: a smaller texture must never exist while its views are not corrected
    bool b = swapEntry(t + 7, (void*)&my_CreateSRV, t[7]), a = b && swapEntry(t + 5, (void*)&my_CreateTexture2D, t[5]);
    g_perfTable = t; Log("TEX watching textures %s, views %s", a ? "on" : "off", b ? "on" : "off");
    return a && b;
}
static void slimStart(ID3D11Device* dev, int level) {
    if (g_slim.from || level < 1) return;
    if (FILE* f = _wfsopen((dllDir() + L"keep_sharp.txt").c_str(), L"r", _SH_DENYNO)) {
        char b[128]; while (fgets(b, sizeof b, f)) if (uint64_t h = strtoull(b, nullptr, 16)) g_slim.keep.insert(h);
        fclose(f);
    }
    if (g_slim.keep.empty()) { Log("SLIM off: keep_sharp.txt is missing, the cockpit would be blurred"); return; }
    if (!hookDevice(dev)) { Log("SLIM off"); return; }
    g_slim.from = level == 1 ? 4096 : 2048;
    Log("SLIM on: halving textures from %u pixels, %zu kept sharp", g_slim.from.load(), g_slim.keep.size());
}
static void slimReport() {
    if (g_slim.from) Log("SLIM halved %u textures while loading (%.1f GB less in total), kept %u sharp, %u could not be halved", g_slim.made.load(), g_slim.saved / 1073741824.0, g_slim.kept.load(), g_slim.failed.load());
}
static void perfStart(ID3D11Device* dev) {
    if (g_perf.on || g_perf.worker.joinable() || !hookDevice(dev)) return;
    std::wstring dir = dllDir() + L"perf"; CreateDirectoryW(dir.c_str(), nullptr);
    SYSTEMTIME s; GetLocalTime(&s); wchar_t name[64];
    swprintf_s(name, L"\\perf-%04d%02d%02d-%02d%02d%02d", s.wYear, s.wMonth, s.wDay, s.wHour, s.wMinute, s.wSecond);
    ComPtr<IDXGIDevice> dx; ComPtr<IDXGIAdapter> ad; g_perf.adapter.Reset();
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dx))) && SUCCEEDED(dx->GetAdapter(&ad))) ad.As(&g_perf.adapter);
    { std::lock_guard<std::mutex> l(g_perf.mx); g_perf.gap.clear(); g_perf.events.clear(); g_perf.lastEnd = {}; }
    g_perf.on = true;
    g_perf.worker = std::thread(perfWorker, dir + name);
}
static void perfStop() {                               // the two calls stay passed on; they just stop taking notes
    g_perf.on = false;
    if (g_perf.worker.joinable()) g_perf.worker.join();
    g_perf.adapter.Reset();
}

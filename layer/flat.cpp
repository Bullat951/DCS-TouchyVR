// The HUD and helmet lines (hud.inc) for DCS on a flat screen, without OpenXR. DCS loads this file as dxgi.dll from its own folder;
// every call goes on to Windows' own dxgi.dll. At the first one, before DCS has its graphics device, the HUD part starts.
// In VR the OpenXR layer (gazeradio.dll) does the same work, so this one stands aside once that is loaded.
#define NOMINMAX
#include <windows.h>
#include <shlobj.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <vector>
#pragma warning(disable : 4505)                        // the performance probe in perf.inc is not used here
using Microsoft::WRL::ComPtr;
using Clock = std::chrono::steady_clock;
static HMODULE g_module;
extern "C" __declspec(dllexport) const char GazeRadioFlat[] = "GazeRadioFlat"; // how the installer knows its own file

// settings and log stay out of DCS's folder: Saved Games\DCS\Scripts\GazeRadio, shared with the VR version
static std::wstring dllDir() {
    static const std::wstring dir = [] {
        wchar_t t[MAX_PATH]{}; if (GetEnvironmentVariableW(L"GAZERADIO_FLAT_DIR", t, MAX_PATH)) return std::wstring(t); // for the test
        PWSTR p = nullptr; std::wstring s; if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_SavedGames, 0, nullptr, &p))) s = p; CoTaskMemFree(p);
        return s + L"\\DCS\\Scripts\\GazeRadio\\";
    }();
    return dir;
}
static void Log(const char* fmt, ...) {
    static std::mutex m; std::lock_guard<std::mutex> l(m);
    static FILE* f = _wfsopen((dllDir() + L"gazeradio-flat.log").c_str(), L"w", _SH_DENYNO);
    if (!f) return;
    SYSTEMTIME t; GetLocalTime(&t); fprintf(f, "%02d:%02d:%02d.%03d ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list a; va_start(a, fmt); vfprintf(f, fmt, a); va_end(a); fputc('\n', f); fflush(f);
}
#define HUD_FLAT
#include "perf.inc"
#include "hud.inc"

static void* real(const char* name) {
    static const HMODULE dll = [] { wchar_t p[MAX_PATH]{}; GetSystemDirectoryW(p, MAX_PATH); wcscat_s(p, L"\\dxgi.dll"); return LoadLibraryExW(p, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }();
    return dll ? (void*)GetProcAddress(dll, name) : nullptr;
}
static void begin() {                                  // only in the game itself, not in its launcher's or browser's processes
    static std::atomic<bool> done{false}; if (done.exchange(true)) return; // starting makes a device, which comes through here again
    wchar_t exe[MAX_PATH]{}; GetModuleFileNameW(nullptr, exe, MAX_PATH); const wchar_t* n = wcsrchr(exe, L'\\');
    if (!n || _wcsicmp(n + 1, L"DCS.exe") || wcsstr(GetCommandLineW(), L"--type=")) return;
    hudStart();
}
extern "C" HRESULT WINAPI flat_CreateDXGIFactory(REFIID id, void** out) {
    auto f = (HRESULT(WINAPI*)(REFIID, void**))real("CreateDXGIFactory"); if (!f) return DXGI_ERROR_UNSUPPORTED; begin(); return f(id, out);
}
extern "C" HRESULT WINAPI flat_CreateDXGIFactory1(REFIID id, void** out) {
    auto f = (HRESULT(WINAPI*)(REFIID, void**))real("CreateDXGIFactory1"); if (!f) return DXGI_ERROR_UNSUPPORTED; begin(); return f(id, out);
}
extern "C" HRESULT WINAPI flat_CreateDXGIFactory2(UINT flags, REFIID id, void** out) {
    auto f = (HRESULT(WINAPI*)(UINT, REFIID, void**))real("CreateDXGIFactory2"); if (!f) return DXGI_ERROR_UNSUPPORTED; begin(); return f(flags, id, out);
}
#pragma comment(linker, "/EXPORT:CreateDXGIFactory=flat_CreateDXGIFactory")
#pragma comment(linker, "/EXPORT:CreateDXGIFactory1=flat_CreateDXGIFactory1")
#pragma comment(linker, "/EXPORT:CreateDXGIFactory2=flat_CreateDXGIFactory2")
// the rest goes straight to Windows' own file
#pragma comment(linker, "/EXPORT:ApplyCompatResolutionQuirking=C:\\Windows\\System32\\dxgi.ApplyCompatResolutionQuirking")
#pragma comment(linker, "/EXPORT:CompatString=C:\\Windows\\System32\\dxgi.CompatString")
#pragma comment(linker, "/EXPORT:CompatValue=C:\\Windows\\System32\\dxgi.CompatValue")
#pragma comment(linker, "/EXPORT:DXGID3D10CreateDevice=C:\\Windows\\System32\\dxgi.DXGID3D10CreateDevice")
#pragma comment(linker, "/EXPORT:DXGID3D10CreateLayeredDevice=C:\\Windows\\System32\\dxgi.DXGID3D10CreateLayeredDevice")
#pragma comment(linker, "/EXPORT:DXGID3D10GetLayeredDeviceSize=C:\\Windows\\System32\\dxgi.DXGID3D10GetLayeredDeviceSize")
#pragma comment(linker, "/EXPORT:DXGID3D10RegisterLayers=C:\\Windows\\System32\\dxgi.DXGID3D10RegisterLayers")
#pragma comment(linker, "/EXPORT:DXGIDeclareAdapterRemovalSupport=C:\\Windows\\System32\\dxgi.DXGIDeclareAdapterRemovalSupport")
#pragma comment(linker, "/EXPORT:DXGIDisableVBlankVirtualization=C:\\Windows\\System32\\dxgi.DXGIDisableVBlankVirtualization")
#pragma comment(linker, "/EXPORT:DXGIDumpJournal=C:\\Windows\\System32\\dxgi.DXGIDumpJournal")
#pragma comment(linker, "/EXPORT:DXGIGetDebugInterface1=C:\\Windows\\System32\\dxgi.DXGIGetDebugInterface1")
#pragma comment(linker, "/EXPORT:DXGIReportAdapterConfiguration=C:\\Windows\\System32\\dxgi.DXGIReportAdapterConfiguration")
#pragma comment(linker, "/EXPORT:PIXBeginCapture=C:\\Windows\\System32\\dxgi.PIXBeginCapture")
#pragma comment(linker, "/EXPORT:PIXEndCapture=C:\\Windows\\System32\\dxgi.PIXEndCapture")
#pragma comment(linker, "/EXPORT:PIXGetCaptureState=C:\\Windows\\System32\\dxgi.PIXGetCaptureState")
#pragma comment(linker, "/EXPORT:SetAppCompatStringPointer=C:\\Windows\\System32\\dxgi.SetAppCompatStringPointer")
#pragma comment(linker, "/EXPORT:UpdateHMDEmulationStatus=C:\\Windows\\System32\\dxgi.UpdateHMDEmulationStatus")
BOOL WINAPI DllMain(HINSTANCE h, DWORD why, LPVOID) { if (why == DLL_PROCESS_ATTACH) { g_module = h; DisableThreadLibraryCalls(h); } return TRUE; }

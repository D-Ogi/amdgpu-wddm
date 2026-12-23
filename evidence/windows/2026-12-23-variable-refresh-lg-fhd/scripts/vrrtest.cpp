// vrrtest - does the refresh of the display follow the frame rate of a full-screen program?
//
// One full-screen window with a flip-model swap chain on the AMD adapter. Each step presents at one frame rate (or at a
// frame time that changes with every frame), and a second thread writes down the time of each vertical blank that
// Windows reports. With a fixed refresh rate the time between two vertical blanks is always the same. With a variable
// refresh rate it is the time between two frames. The program prints one line per step; it changes no setting.
//
//   vrrtest --steps 50,60,72,85,97,j --seconds 5 --tearing 1 --fullscreen 0 --out C:\...\run.txt
//
// Step "j" takes a new frame time for each frame, between the rates of --jitter-low and --jitter-high.
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_6.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <atomic>
#include <string>
#include <thread>
#include <vector>

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T* operator->() const { return p; }
    operator T*() const { return p; }
    T** operator&() { return &p; }
};

static FILE* g_Out;
static double g_QpcMs;                       // milliseconds of one count
static double NowMs() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return (double)t.QuadPart * g_QpcMs; }

static void Say(const char* format, ...)
{
    va_list a;
    va_start(a, format);
    if (g_Out) { vfprintf(g_Out, format, a); fflush(g_Out); }
    va_end(a);
    va_start(a, format);
    vprintf(format, a);
    fflush(stdout);
    va_end(a);
}

static LRESULT CALLBACK Proc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    if (m == WM_KEYDOWN && wp == VK_ESCAPE) { PostQuitMessage(0); return 0; }
    if (m == WM_SETCURSOR) { SetCursor(nullptr); return TRUE; }
    return DefWindowProcW(w, m, wp, lp);
}

struct Stat { size_t n = 0; double mean = 0, sd = 0, lo = 0, hi = 0; };
static Stat Of(const std::vector<double>& v)
{
    Stat s;
    s.n = v.size();
    if (v.empty()) return s;
    s.lo = s.hi = v[0];
    double sum = 0;
    for (double x : v) { sum += x; s.lo = x < s.lo ? x : s.lo; s.hi = x > s.hi ? x : s.hi; }
    s.mean = sum / (double)v.size();
    double q = 0;
    for (double x : v) q += (x - s.mean) * (x - s.mean);
    s.sd = sqrt(q / (double)v.size());
    return s;
}

// The adapter with this PCI vendor and its first output.
static bool Find(UINT vendor, IDXGIAdapter1** adapter, IDXGIOutput** output)
{
    Com<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return false;
    for (UINT i = 0;; ++i) {
        IDXGIAdapter1* a = nullptr;
        if (f->EnumAdapters1(i, &a) == DXGI_ERROR_NOT_FOUND) return false;
        DXGI_ADAPTER_DESC1 d;
        if (SUCCEEDED(a->GetDesc1(&d)) && d.VendorId == vendor && SUCCEEDED(a->EnumOutputs(0, output))) { *adapter = a; return true; }
        a->Release();
    }
}

int wmain(int argc, wchar_t** argv)
{
    std::vector<double> steps;                // frames per second; 0 = jitter
    double seconds = 5, jitterLow = 55, jitterHigh = 95;
    int tearing = 1, fullscreen = 0, sync = 0;
    std::wstring out, dump;
    for (int i = 1; i + 1 < argc; i += 2) {
        std::wstring k = argv[i], v = argv[i + 1];
        if (k == L"--steps") {
            size_t at = 0;
            while (at <= v.size()) {
                size_t c = v.find(L',', at);
                if (c == std::wstring::npos) c = v.size();
                std::wstring one = v.substr(at, c - at);
                if (!one.empty()) steps.push_back(one == L"j" ? 0.0 : _wtof(one.c_str()));
                at = c + 1;
            }
        } else if (k == L"--seconds") seconds = _wtof(v.c_str());
        else if (k == L"--tearing") tearing = _wtoi(v.c_str());
        else if (k == L"--sync") sync = _wtoi(v.c_str());
        else if (k == L"--fullscreen") fullscreen = _wtoi(v.c_str());
        else if (k == L"--jitter-low") jitterLow = _wtof(v.c_str());
        else if (k == L"--jitter-high") jitterHigh = _wtof(v.c_str());
        else if (k == L"--out") out = v;
        else if (k == L"--dump") dump = v;
        else { fwprintf(stderr, L"unknown option %s\n", k.c_str()); return 2; }
    }
    if (steps.empty()) { fprintf(stderr, "usage: vrrtest --steps 50,60,j [--seconds 5] [--tearing 1] [--sync 0] [--fullscreen 0] [--out file] [--dump file]\n"); return 2; }
    if (seconds < 1 || seconds > 20 || steps.size() > 12) { fprintf(stderr, "a step has 1 to 20 seconds, a run at most 12 steps\n"); return 2; }
    if (!out.empty()) (void)_wfopen_s(&g_Out, out.c_str(), L"w");
    LARGE_INTEGER hz;
    QueryPerformanceFrequency(&hz);
    g_QpcMs = 1000.0 / (double)hz.QuadPart;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    Com<IDXGIAdapter1> adapter;
    Com<IDXGIOutput> output;
    if (!Find(0x1002, &adapter, &output)) { Say("no AMD adapter with an output in this session\n"); return 3; }
    DXGI_ADAPTER_DESC1 ad;
    DXGI_OUTPUT_DESC od;
    adapter->GetDesc1(&ad);
    output->GetDesc(&od);
    const RECT r = od.DesktopCoordinates;
    const UINT W = (UINT)(r.right - r.left), H = (UINT)(r.bottom - r.top);
    DEVMODEW dm = {};
    dm.dmSize = sizeof(dm);
    EnumDisplaySettingsW(od.DeviceName, ENUM_CURRENT_SETTINGS, &dm);
    Say("adapter %ls, output %ls %ux%u %lu Hz\n", ad.Description, od.DeviceName, W, H, dm.dmDisplayFrequency);

    WNDCLASSW wc = {};
    wc.lpfnWndProc = Proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"vrrtest";
    RegisterClassW(&wc);
    HWND w = CreateWindowExW(WS_EX_TOPMOST, wc.lpszClassName, L"vrrtest", WS_POPUP, r.left, r.top, (int)W, (int)H, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(w, SW_SHOW);
    // A program that the task scheduler starts has no right to the foreground: the taskbar stays above the window and
    // Windows composes every frame. One tap of the ALT key gives that right.
    keybd_event(VK_MENU, 0, 0, 0);
    SetForegroundWindow(w);
    keybd_event(VK_MENU, 0, KEYEVENTF_KEYUP, 0);
    SetWindowPos(w, HWND_TOPMOST, r.left, r.top, (int)W, (int)H, SWP_SHOWWINDOW);

    Com<ID3D11Device> dev;
    Com<ID3D11DeviceContext> ctx;
    HRESULT hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
    if (FAILED(hr)) { Say("D3D11CreateDevice 0x%08lX\n", hr); return 4; }
    Com<IDXGIFactory5> factory;
    adapter->GetParent(IID_PPV_ARGS(&factory));
    BOOL allow = FALSE;
    if (factory) factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &allow, sizeof(allow));
    Say("Windows allows tearing: %d; this run: tearing %d, sync interval %d, exclusive full screen %d\n", allow, tearing, sync, fullscreen);
    const bool tear = tearing && allow;
    DXGI_SWAP_CHAIN_DESC1 sd = {};
    sd.Width = W;
    sd.Height = H;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.BufferCount = 3;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.Flags = (tear ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u) | (fullscreen ? DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH : 0u);
    Com<IDXGISwapChain1> sc;
    hr = factory->CreateSwapChainForHwnd(dev, w, &sd, nullptr, nullptr, &sc);
    if (FAILED(hr)) { Say("CreateSwapChainForHwnd 0x%08lX\n", hr); return 5; }
    factory->MakeWindowAssociation(w, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
    if (fullscreen) {
        hr = sc->SetFullscreenState(TRUE, output);
        Say("SetFullscreenState 0x%08lX\n", hr);
        hr = sc->ResizeBuffers(0, W, H, DXGI_FORMAT_UNKNOWN, sd.Flags);
        if (FAILED(hr)) { Say("ResizeBuffers 0x%08lX\n", hr); return 6; }
    }
    Com<IDXGIDevice1> dd;
    if (SUCCEEDED(dev->QueryInterface(IID_PPV_ARGS(&dd)))) dd->SetMaximumFrameLatency(1);

    // One white texture as the source of each rectangle: a copy of a box needs no shader.
    D3D11_TEXTURE2D_DESC td = {};
    td.Width = W;
    td.Height = H;
    td.MipLevels = td.ArraySize = 1;
    td.Format = sd.Format;
    td.SampleDesc.Count = 1;
    td.BindFlags = D3D11_BIND_RENDER_TARGET;
    Com<ID3D11Texture2D> white;
    Com<ID3D11RenderTargetView> whiteView;
    if (FAILED(dev->CreateTexture2D(&td, nullptr, &white)) || FAILED(dev->CreateRenderTargetView(white, nullptr, &whiteView))) { Say("no source texture\n"); return 7; }
    const float one[4] = { 1, 1, 1, 1 }, dark[4] = { 0.06f, 0.07f, 0.10f, 1 };
    ctx->ClearRenderTargetView(whiteView, one);

    std::atomic<bool> stop{ false };
    std::vector<double> blanks;
    blanks.reserve(200000);
    std::thread watcher([&] {
        Com<IDXGIAdapter1> a;
        Com<IDXGIOutput> o;
        if (!Find(0x1002, &a, &o)) return;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        while (!stop.load(std::memory_order_relaxed)) {
            if (FAILED(o->WaitForVBlank())) { Sleep(1); continue; }
            if (blanks.size() < blanks.capacity()) blanks.push_back(NowMs());
        }
    });
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);

    Say("the window has the foreground: %d\n", GetForegroundWindow() == w);
    Com<IDXGISwapChainMedia> media;
    sc->QueryInterface(IID_PPV_ARGS(&media));

    // path: how Windows shows the frames of the step. 0 composed by the desktop, 1 overlay, 2 straight to the screen.
    struct Span { double fps, from, to; std::vector<double> presents; HRESULT hr; UINT refreshes; unsigned path[4]; };
    std::vector<Span> spans;
    unsigned seed = 12345;
    bool quit = false;
    const double begin = NowMs();
    for (size_t s = 0; s < steps.size() && !quit; ++s) {
        Span span = { steps[s], NowMs(), 0, {}, S_OK, 0, {} };
        DXGI_FRAME_STATISTICS first = {}, last = {};
        double next = NowMs();
        const double until = next + seconds * 1000.0;
        while (NowMs() < until && !quit) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { if (m.message == WM_QUIT) quit = true; TranslateMessage(&m); DispatchMessageW(&m); }
            Com<ID3D11Texture2D> back;
            Com<ID3D11RenderTargetView> view;
            if (FAILED(sc->GetBuffer(0, IID_PPV_ARGS(&back))) || FAILED(dev->CreateRenderTargetView(back, nullptr, &view))) { span.hr = E_FAIL; break; }
            ctx->ClearRenderTargetView(view, dark);
            auto box = [&](int x, int y, int cx, int cy) {
                if (x < 0) { cx += x; x = 0; }
                if (y < 0) { cy += y; y = 0; }
                if (x + cx > (int)W) cx = (int)W - x;
                if (y + cy > (int)H) cy = (int)H - y;
                if (cx <= 0 || cy <= 0) return;
                D3D11_BOX b = { 0, 0, 0, (UINT)cx, (UINT)cy, 1 };
                ctx->CopySubresourceRegion(back, 0, (UINT)x, (UINT)y, 0, white, 0, &b);
            };
            // The moving bar: a torn picture cuts it.
            const int bar = (int)W / 40;
            box((int)fmod((NowMs() - begin) * (double)W / 2400.0, (double)(W + (UINT)bar)) - bar, (int)H / 4, bar, (int)H / 2);
            // The frame rate of the step in seven-segment digits; three middle bars for the changing one.
            static const unsigned char seg[10] = { 0x77, 0x24, 0x5D, 0x6D, 0x2E, 0x6B, 0x7B, 0x25, 0x7F, 0x6F };
            const int u = (int)H / 60, dh = u * 5;
            char text[8];
            if (steps[s] > 0) snprintf(text, sizeof(text), "%.0f", steps[s]); else snprintf(text, sizeof(text), "---");
            for (int k = 0; text[k]; ++k) {
                const int x0 = u * 3 + k * u * 7, y0 = u * 3;
                const unsigned g = text[k] == '-' ? 0x08u : seg[text[k] - '0'];
                if (g & 0x01) box(x0 + u, y0, dh - u, u);
                if (g & 0x02) box(x0, y0 + u, u, dh - u);
                if (g & 0x04) box(x0 + dh, y0 + u, u, dh - u);
                if (g & 0x08) box(x0 + u, y0 + dh, dh - u, u);
                if (g & 0x10) box(x0, y0 + dh + u, u, dh - u);
                if (g & 0x20) box(x0 + dh, y0 + dh + u, u, dh - u);
                if (g & 0x40) box(x0 + u, y0 + 2 * dh, dh - u, u);
            }
            double period = steps[s] > 0 ? 1000.0 / steps[s] : 0;
            if (steps[s] <= 0) {
                seed = seed * 1103515245u + 12345u;
                const double k = (double)((seed >> 16) & 0x7FFF) / 32767.0;
                period = 1000.0 / jitterHigh + k * (1000.0 / jitterLow - 1000.0 / jitterHigh);
            }
            next += period;
            const double left = next - NowMs();
            if (left > 1.2 && timer) {
                LARGE_INTEGER due;
                due.QuadPart = -(LONGLONG)((left - 0.8) * 10000.0);
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, 100);
            }
            while (NowMs() < next) YieldProcessor();
            if (NowMs() - next > 100) next = NowMs();
            span.hr = sc->Present((UINT)sync, tear && !sync && !fullscreen ? DXGI_PRESENT_ALLOW_TEARING : 0);
            if (FAILED(span.hr)) break;
            span.presents.push_back(NowMs());
            DXGI_FRAME_STATISTICS fs;
            if (SUCCEEDED(sc->GetFrameStatistics(&fs))) { if (!first.PresentCount) first = fs; last = fs; }
            DXGI_FRAME_STATISTICS_MEDIA fm = {};
            if (media.p && SUCCEEDED(media->GetFrameStatisticsMedia(&fm)) && (unsigned)fm.CompositionMode < 4) ++span.path[fm.CompositionMode];
        }
        span.to = NowMs();
        span.refreshes = last.SyncRefreshCount - first.SyncRefreshCount;
        spans.push_back(span);
        if (FAILED(span.hr)) break;
    }
    stop = true;
    watcher.join();

    Say("step  frames/s wanted  frames/s real   vertical blanks/s   time between blanks: mean  sd  min  max (ms)   blanks per frame   followed\n");
    for (const Span& s : spans) {
        std::vector<double> gaps, frames;
        // The first half second belongs to the change of the rate.
        for (size_t i = 1; i < blanks.size(); ++i) if (blanks[i - 1] >= s.from + 500 && blanks[i] <= s.to) gaps.push_back(blanks[i] - blanks[i - 1]);
        for (size_t i = 1; i < s.presents.size(); ++i) if (s.presents[i - 1] >= s.from + 500) frames.push_back(s.presents[i] - s.presents[i - 1]);
        const Stat g = Of(gaps), f = Of(frames);
        // Followed: how many blank intervals are within 0.4 ms of the frame interval that ended nearest to them.
        size_t near_ = 0, at = 0;
        for (size_t i = 1; i < blanks.size(); ++i) {
            if (blanks[i - 1] < s.from + 500 || blanks[i] > s.to) continue;
            while (at + 1 < s.presents.size() && fabs(s.presents[at + 1] - blanks[i]) <= fabs(s.presents[at] - blanks[i])) ++at;
            if (at > 0 && fabs((s.presents[at] - s.presents[at - 1]) - (blanks[i] - blanks[i - 1])) < 0.4) ++near_;
        }
        char want[16];
        if (s.fps > 0) snprintf(want, sizeof(want), "%.0f", s.fps); else snprintf(want, sizeof(want), "%.0f-%.0f", jitterLow, jitterHigh);
        Say("%s %s wanted, %.2f real, blanks %.2f/s, gap mean %.3f sd %.3f min %.3f max %.3f ms, %.3f blanks per frame, followed %.1f%%, present 0x%08lX, dxgi refreshes %u, path composed %u overlay %u none %u failure %u\n",
            s.fps > 0 ? "rate  " : "jitter", want, f.mean > 0 ? 1000.0 / f.mean : 0.0, g.mean > 0 ? 1000.0 / g.mean : 0.0, g.mean, g.sd, g.lo, g.hi,
            f.n ? (double)g.n / (double)f.n : 0.0, g.n ? 100.0 * (double)near_ / (double)g.n : 0.0, s.hr, s.refreshes,
            s.path[0], s.path[1], s.path[2], s.path[3]);
    }
    if (!dump.empty()) {
        FILE* d = nullptr;
        if (_wfopen_s(&d, dump.c_str(), L"w") == 0 && d) {
            fprintf(d, "kind,ms\n");
            for (double b : blanks) fprintf(d, "blank,%.4f\n", b - begin);
            for (const Span& s : spans) for (double p : s.presents) fprintf(d, "present,%.4f\n", p - begin);
            fclose(d);
        }
    }
    // The results are in the file before the window leaves the screen: a driver that stops there does not take them along.
    if (fullscreen) Say("leave the full screen 0x%08lX\n", sc->SetFullscreenState(FALSE, nullptr));
    DestroyWindow(w);
    Say("done\n");
    if (g_Out) fclose(g_Out);
    return 0;
}

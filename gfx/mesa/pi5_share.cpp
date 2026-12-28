/* Tests sharing pictures: between two devices, with the normal driver in another
 * process ("pair"), and with the desktop ("window blt" or "window flip"). */
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>

static int fail(const char *what, HRESULT hr) { printf("FAIL: %s 0x%08lx\n", what, (unsigned long)hr); fflush(stdout); return 1; }

static LONG CALLBACK debug_text(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode == 0x40010006 && e->ExceptionRecord->NumberParameters >= 2) {
        const char *text = (const char *)e->ExceptionRecord->ExceptionInformation[1];
        if (strstr(text, "share:") || strstr(text, "SetError") || strstr(text, "MESA") || strstr(text, "pi5:")) {
            printf("  debug: %s", text); fflush(stdout);
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (e->ExceptionRecord->ExceptionCode == 0xC0000005) {
        HMODULE m = NULL; char name[MAX_PATH] = "?";
        GetModuleHandleExA(6, (LPCSTR)e->ContextRecord->Pc, &m);
        if (m) GetModuleFileNameA(m, name, sizeof(name));
        printf("CRASH in %s+0x%llx, called from +0x%llx\n", name,
               (unsigned long long)(e->ContextRecord->Pc - (DWORD64)m), (unsigned long long)(e->ContextRecord->Lr - (DWORD64)m));
        fflush(stdout); ExitProcess(3);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static HRESULT device(ID3D11Device **dev, ID3D11DeviceContext **ctx, IDXGIFactory1 **factory)
{
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)factory);
    if (FAILED(hr)) return hr;
    IDXGIAdapter1 *adapter = NULL;
    for (UINT i = 0; (*factory)->EnumAdapters1(i, &adapter) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 d; adapter->GetDesc1(&d);
        if (d.VendorId != 0x1414) break;
        adapter = NULL;
    }
    if (!adapter) return E_FAIL;
    D3D_FEATURE_LEVEL level = D3D_FEATURE_LEVEL_10_0;
    return D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, D3D11_CREATE_DEVICE_BGRA_SUPPORT, &level, 1,
                             D3D11_SDK_VERSION, dev, NULL, ctx);
}

/* Fills with one color, and another in a box, so that position errors show. */
static HRESULT paint(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *t, UINT back, UINT box)
{
    ID3D11RenderTargetView *view = NULL;
    HRESULT hr = dev->CreateRenderTargetView(t, NULL, &view);
    if (FAILED(hr)) return hr;
    float c[4] = {((back >> 16) & 255) / 255.f, ((back >> 8) & 255) / 255.f, (back & 255) / 255.f, 1.f};
    ctx->ClearRenderTargetView(view, c);
    static UINT pixels[32 * 16];
    for (int i = 0; i < 32 * 16; i++) pixels[i] = box | 0xff000000;
    D3D11_BOX where = {40, 24, 0, 72, 40, 1};
    ctx->UpdateSubresource(t, 0, &where, pixels, 32 * 4, 0);
    view->Release();
    return S_OK;
}

static bool check(ID3D11Device *dev, ID3D11DeviceContext *ctx, ID3D11Texture2D *t, UINT back, UINT box, const char *name)
{
    D3D11_TEXTURE2D_DESC d; t->GetDesc(&d);
    d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.MiscFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D *copy = NULL; D3D11_MAPPED_SUBRESOURCE map;
    HRESULT hr = dev->CreateTexture2D(&d, NULL, &copy);
    if (FAILED(hr)) { fail("staging", hr); return false; }
    ctx->CopyResource(copy, t);
    hr = ctx->Map(copy, 0, D3D11_MAP_READ, 0, &map);
    if (FAILED(hr)) { fail("map", hr); return false; }
    unsigned wrong = 0; UINT first = 0, fx = 0, fy = 0;
    for (UINT y = 0; y < d.Height; y++) for (UINT x = 0; x < d.Width; x++) {
        UINT v = ((UINT *)((BYTE *)map.pData + y * map.RowPitch))[x] & 0xffffff;
        UINT want = (x >= 40 && x < 72 && y >= 24 && y < 40 ? box : back) & 0xffffff;
        if (v != want && !wrong++) { first = v; fx = x; fy = y; }
    }
    ctx->Unmap(copy, 0); copy->Release();
    if (wrong) printf("%s: WRONG, %u pixels, first %06x at %u,%u\n", name, wrong, first, fx, fy);
    else printf("%s: ok, %u pixels\n", name, d.Width * d.Height);
    fflush(stdout);
    return !wrong;
}

static int child(const char *text)
{
    ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL; IDXGIFactory1 *f = NULL; ID3D11Texture2D *t = NULL;
    HRESULT hr = device(&dev, &ctx, &f);
    if (FAILED(hr)) return fail("child device", hr);
    hr = dev->OpenSharedResource((HANDLE)(ULONG_PTR)strtoull(text, NULL, 16), __uuidof(ID3D11Texture2D), (void **)&t);
    if (FAILED(hr)) return fail("child open", hr);
    printf("child uses mesa: %s\n", GetModuleHandleA("pi5_d3d10.dll") ? "yes" : "no"); fflush(stdout);
    return check(dev, ctx, t, 0x2060a0, 0xffe010, "normal driver reads Mesa's picture") ? 0 : 1;
}

static int pair(void)
{
    ID3D11Device *a = NULL, *b = NULL; ID3D11DeviceContext *ca = NULL, *cb = NULL; IDXGIFactory1 *f = NULL;
    HRESULT hr = device(&a, &ca, &f);
    if (SUCCEEDED(hr)) hr = device(&b, &cb, &f);
    if (FAILED(hr)) return fail("devices", hr);
    D3D11_TEXTURE2D_DESC d = {333, 219, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0}, D3D11_USAGE_DEFAULT,
                              D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_SHARED};
    ID3D11Texture2D *ta = NULL, *tb = NULL; IDXGIResource *r = NULL; HANDLE h = NULL;
    hr = a->CreateTexture2D(&d, NULL, &ta);
    if (FAILED(hr)) return fail("shared texture", hr);
    ta->QueryInterface(__uuidof(IDXGIResource), (void **)&r); r->GetSharedHandle(&h);
    printf("mesa: %s, shared handle %p\n", GetModuleHandleA("pi5_d3d10.dll") ? "yes" : "no", h); fflush(stdout);
    hr = b->OpenSharedResource(h, __uuidof(ID3D11Texture2D), (void **)&tb);
    if (FAILED(hr)) return fail("open shared texture", hr);
    bool ok = true;
    if (FAILED(hr = paint(a, ca, ta, 0xc03010, 0x10d040))) return fail("paint", hr);
    ca->Flush();
    ok &= check(b, cb, tb, 0xc03010, 0x10d040, "second device reads first picture");
    paint(a, ca, ta, 0x2060a0, 0xffe010); ca->Flush(); cb->Flush();
    ok &= check(b, cb, tb, 0x2060a0, 0xffe010, "second device reads second picture");

    char self[MAX_PATH], line[MAX_PATH + 64]; GetModuleFileNameA(NULL, self, MAX_PATH);
    snprintf(line, sizeof(line), "\"%s\" child %llx", self, (unsigned long long)(ULONG_PTR)h);
    SetEnvironmentVariableA("PI5_MESA", NULL);
    STARTUPINFOA si = {sizeof(si)}; PROCESS_INFORMATION pi; DWORD code = 99;
    si.dwFlags = STARTF_USESTDHANDLES; si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE); si.hStdError = si.hStdOutput;
    if (CreateProcessA(NULL, line, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
        if (WaitForSingleObject(pi.hProcess, 15000)) TerminateProcess(pi.hProcess, 98);
        GetExitCodeProcess(pi.hProcess, &code);
    }
    ok &= code == 0;
    tb->Release(); r->Release(); ta->Release();
    printf(ok ? "PASS: pictures are shared\n" : "FAIL: sharing (child exit %lu)\n", code);
    return !ok;
}

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) { return DefWindowProcA(w, m, wp, lp); }
static void pump(void) { MSG m; while (PeekMessageA(&m, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageA(&m); } }

static int window(bool flip)
{
    WNDCLASSA c = {}; c.lpfnWndProc = proc; c.hInstance = GetModuleHandleA(NULL); c.lpszClassName = "pi5share";
    RegisterClassA(&c);
    HWND w = CreateWindowExA(WS_EX_TOPMOST, "pi5share", "Mesa window test", WS_POPUP | WS_VISIBLE, 200, 150, 800, 600, NULL, NULL, c.hInstance, NULL);
    if (!w) return fail("window", GetLastError());
    ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL; IDXGIFactory1 *f = NULL; IDXGISwapChain *chain = NULL;
    HRESULT hr = device(&dev, &ctx, &f);
    if (FAILED(hr)) return fail("device", hr);
    DXGI_SWAP_CHAIN_DESC d = {};
    d.BufferDesc.Width = 800; d.BufferDesc.Height = 600; d.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.OutputWindow = w; d.Windowed = TRUE;
    d.BufferCount = flip ? 2 : 1; d.SwapEffect = flip ? DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL : DXGI_SWAP_EFFECT_DISCARD;
    hr = f->CreateSwapChain(dev, &d, &chain);
    if (FAILED(hr)) return fail("CreateSwapChain", hr);
    printf("mesa: %s, swap chain created\n", GetModuleHandleA("pi5_d3d10.dll") ? "yes" : "no"); fflush(stdout);
    static const UINT colors[] = {0x3060c0, 0xc06030};
    LARGE_INTEGER q, s, e; QueryPerformanceFrequency(&q); QueryPerformanceCounter(&s);
    const int frames = 240;
    for (int i = 0; i < frames; i++) {
        ID3D11Texture2D *back = NULL;
        hr = chain->GetBuffer(0, __uuidof(ID3D11Texture2D), (void **)&back);
        if (SUCCEEDED(hr)) hr = paint(dev, ctx, back, colors[(i / 30) & 1], 0xffffff);
        if (back) back->Release();
        if (SUCCEEDED(hr)) hr = chain->Present(0, 0);
        if (FAILED(hr)) return fail("frame", hr);
        pump();
    }
    QueryPerformanceCounter(&e);
    printf("%d frames, %.1f per second\n", frames, frames * (double)q.QuadPart / (e.QuadPart - s.QuadPart));
    Sleep(500); pump();
    HDC screen = GetDC(NULL);
    COLORREF inside = GetPixel(screen, 200 + 50, 150 + 30), outside = GetPixel(screen, 200 + 400, 150 + 300);
    UINT want = colors[((frames - 1) / 30) & 1];
    UINT out = (GetRValue(outside) << 16) | (GetGValue(outside) << 8) | GetBValue(outside);
    bool ok = inside == 0xffffff && out == want;
    printf("screen shows box %06lx, background %06x, wanted %06x\n", (unsigned long)inside, out, want);
    printf(ok ? "PASS: the window shows Mesa's picture\n" : "FAIL: the window shows something else\n");
    chain->Release(); DestroyWindow(w);
    return !ok;
}

int main(int argc, char **argv)
{
    AddVectoredExceptionHandler(1, debug_text);
    if (argc > 2 && !strcmp(argv[1], "child")) return child(argv[2]);
    SetEnvironmentVariableA("PI5_MESA", argc > 1 && !strcmp(argv[argc - 1], "base") ? NULL : "1");
    if (argc > 2 && !strcmp(argv[1], "window")) return window(!strcmp(argv[2], "flip"));
    return pair();
}

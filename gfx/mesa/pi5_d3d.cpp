/* Draws one triangle with Direct3D 10 through pi5_d3d10.dll and checks the pixels.
 * The DLL is loaded as a "software" rasterizer, so only this process uses it. */
#include <windows.h>
#include <d3d11.h>
#include <d3dcompiler.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <stdarg.h>

#define SIZE_ 256

static void say(const char *s) { printf("%s\n", s); fflush(stdout); }
/* Own output handle: a driver must not be able to silence the test. */
static HANDLE out;
static int print_out(const char *format, ...)
{
    char text[2048]; va_list ap; DWORD done;
    va_start(ap, format); int n = vsnprintf(text, sizeof(text), format, ap); va_end(ap);
    if (n > (int)sizeof(text) - 1) n = sizeof(text) - 1;
    if (n > 0) WriteFile(out, text, n, &done, NULL);
    return n;
}
#define printf print_out

static int fail(const char *what, HRESULT hr) { printf("FAIL: %s 0x%08lx\n", what, (unsigned long)hr); fflush(stdout); return 1; }

static bool made;

static void walk(CONTEXT c)
{
    for (int i = 0; i < 32 && c.Pc; ++i) {
        HMODULE m = NULL; char name[MAX_PATH] = "?";
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           (LPCSTR)c.Pc, &m);
        if (m) GetModuleFileNameA(m, name, sizeof(name));
        const char *slash = strrchr(name, '\\');
        printf("frame %d: %s+0x%llx\n", i, slash ? slash + 1 : name, (unsigned long long)(c.Pc - (DWORD64)m));
        DWORD64 base = 0;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Pc, &base, NULL);
        if (!f) { if (c.Pc == c.Lr) break; c.Pc = c.Lr; continue; }
        void *handler; DWORD64 frame;
        RtlVirtualUnwind(0, base, c.Pc, f, &c, &handler, &frame, NULL);
    }
}

static LONG WINAPI crashed(EXCEPTION_POINTERS *e)
{
    printf("CRASH code %08lx access %llu at %llx\n", e->ExceptionRecord->ExceptionCode,
           (unsigned long long)e->ExceptionRecord->ExceptionInformation[0],
           (unsigned long long)e->ExceptionRecord->ExceptionInformation[1]);
    walk(*e->ContextRecord);
    fflush(stdout);
    ExitProcess(3);
}

/* The layer reports what it does not support through OutputDebugString. */
static LONG CALLBACK debug_text(EXCEPTION_POINTERS *e)
{
    if (e->ExceptionRecord->ExceptionCode == 0x40010006 && e->ExceptionRecord->NumberParameters >= 2) {
        const char *text = (const char *)e->ExceptionRecord->ExceptionInformation[1];
        printf("  debug: %s", text);
        fflush(stdout);
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (e->ExceptionRecord->ExceptionCode == 0xE06D7363 && !made) { /* C++ throw inside the runtime */
        const DWORD *thrown = (const DWORD *)e->ExceptionRecord->ExceptionInformation[1];
        printf("  thrown: %08lx\n", thrown ? (unsigned long)*thrown : 0);
        walk(*e->ContextRecord);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static const char shader[] =
    "struct V { float4 p : POSITION; float4 c : COLOR; };\n"
    "struct P { float4 p : SV_Position; float4 c : COLOR; };\n"
    "P vs(V v) { P o; o.p = v.p; o.c = v.c; return o; }\n"
    "float4 ps(P p) : SV_Target { return p.c; }\n";

int main(int argc, char **argv)
{
    DuplicateHandle(GetCurrentProcess(), GetStdHandle(STD_OUTPUT_HANDLE), GetCurrentProcess(), &out,
                    0, FALSE, DUPLICATE_SAME_ACCESS);
    SetUnhandledExceptionFilter(crashed);
    AddVectoredExceptionHandler(1, debug_text);
    /* Ask the installed driver's switch DLL for Mesa; "base" keeps the original. */
    bool base = argc > 1 && !strcmp(argv[1], "base");
    if (!base) SetEnvironmentVariableA("PI5_MESA", "1");
    if (!base && argc > 1) SetEnvironmentVariableA("PI5_MESA_DDI", argv[1]); /* 10.0 to 11.2 */
    if (!base && argc > 2) SetEnvironmentVariableA("PI5_MESA_TEST", argv[2]);
    IDXGIFactory1 *factory = NULL; IDXGIAdapter1 *adapter = NULL, *each;
    HRESULT hr = CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&factory);
    if (FAILED(hr)) return fail("CreateDXGIFactory1", hr);
    for (UINT i = 0; factory->EnumAdapters1(i, &each) == S_OK; i++) {
        DXGI_ADAPTER_DESC1 desc; each->GetDesc1(&desc);
        printf("adapter %u: %ls, vendor %04x, flags %u\n", i, desc.Description, desc.VendorId, (unsigned)desc.Flags);
        if (!adapter && desc.VendorId != 0x1414 && !(desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) adapter = each;
    }
    fflush(stdout);
    if (!adapter) return fail("no hardware adapter", 0);
    ID3D11Device *dev = NULL; ID3D11DeviceContext *ctx = NULL;
    D3D_FEATURE_LEVEL wanted = D3D_FEATURE_LEVEL_10_0, got;
    hr = D3D11CreateDevice(adapter, D3D_DRIVER_TYPE_UNKNOWN, NULL, 0, &wanted, 1,
                           D3D11_SDK_VERSION, &dev, &got, &ctx);
    printf("mesa driver loaded: %s\n", GetModuleHandleA("pi5_d3d10.dll") ? "yes" : "no");
    if (FAILED(hr)) return fail("D3D11CreateDevice", hr);
    made = true;
    printf("device: created, feature level %x\n", (unsigned)got); fflush(stdout);

    HMODULE compiler = LoadLibraryA("d3dcompiler_47.dll");
    pD3DCompile compile = compiler ? (pD3DCompile)(void *)GetProcAddress(compiler, "D3DCompile") : NULL;
    if (!compile) return fail("no shader compiler", GetLastError());
    ID3DBlob *vsb = NULL, *psb = NULL, *errors = NULL;
    hr = compile(shader, sizeof(shader) - 1, "s", NULL, NULL, "vs", "vs_4_0", 0, 0, &vsb, &errors);
    if (FAILED(hr)) return fail("vertex shader compile", hr);
    hr = compile(shader, sizeof(shader) - 1, "s", NULL, NULL, "ps", "ps_4_0", 0, 0, &psb, &errors);
    if (FAILED(hr)) return fail("pixel shader compile", hr);
    ID3D11VertexShader *vs = NULL; ID3D11PixelShader *ps = NULL; ID3D11InputLayout *layout = NULL;
    hr = dev->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), NULL, &vs);
    if (FAILED(hr)) return fail("CreateVertexShader", hr);
    hr = dev->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), NULL, &ps);
    if (FAILED(hr)) return fail("CreatePixelShader", hr);
    const D3D11_INPUT_ELEMENT_DESC elements[2] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 16, D3D11_INPUT_PER_VERTEX_DATA, 0},
    };
    hr = dev->CreateInputLayout(elements, 2, vsb->GetBufferPointer(), vsb->GetBufferSize(), &layout);
    if (FAILED(hr)) return fail("CreateInputLayout", hr);
    say("shaders: created");

    static const float vertices[3][8] = {
        { 0.0f,  0.8f, 0, 1,  1, 0, 0, 1},
        { 0.8f, -0.8f, 0, 1,  1, 0, 0, 1},
        {-0.8f, -0.8f, 0, 1,  1, 0, 0, 1},
    };
    D3D11_BUFFER_DESC bd = {sizeof(vertices), D3D11_USAGE_DEFAULT, D3D11_BIND_VERTEX_BUFFER, 0, 0, 0};
    D3D11_SUBRESOURCE_DATA init = {vertices, 0, 0};
    ID3D11Buffer *vb = NULL;
    hr = dev->CreateBuffer(&bd, &init, &vb);
    if (FAILED(hr)) return fail("CreateBuffer", hr);
    D3D11_TEXTURE2D_DESC td = {SIZE_, SIZE_, 1, 1, DXGI_FORMAT_B8G8R8A8_UNORM, {1, 0},
                               D3D11_USAGE_DEFAULT, D3D11_BIND_RENDER_TARGET, 0, 0};
    ID3D11Texture2D *target = NULL, *staging = NULL; ID3D11RenderTargetView *rtv = NULL;
    hr = dev->CreateTexture2D(&td, NULL, &target);
    if (FAILED(hr)) return fail("CreateTexture2D", hr);
    hr = dev->CreateRenderTargetView(target, NULL, &rtv);
    if (FAILED(hr)) return fail("CreateRenderTargetView", hr);
    td.Usage = D3D11_USAGE_STAGING; td.BindFlags = 0; td.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    hr = dev->CreateTexture2D(&td, NULL, &staging);
    if (FAILED(hr)) return fail("CreateTexture2D staging", hr);
    say("buffers: created");

    UINT stride = 32, offset = 0;
    D3D11_VIEWPORT vp = {0, 0, SIZE_, SIZE_, 0, 1};
    const float blue[4] = {0, 0, 1, 1};
    ctx->OMSetRenderTargets(1, &rtv, NULL);
    ctx->RSSetViewports(1, &vp);
    ctx->IASetInputLayout(layout);
    ctx->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs, NULL, 0);
    ctx->PSSetShader(ps, NULL, 0);
    ctx->ClearRenderTargetView(rtv, blue);
    ctx->Draw(3, 0);
    say("draw: recorded");
    ctx->CopyResource(staging, target);
    D3D11_MAPPED_SUBRESOURCE map;
    hr = ctx->Map(staging, 0, D3D11_MAP_READ, 0, &map);
    if (FAILED(hr)) return fail("Map", hr);
    uint32_t center, corner; unsigned red = 0, blueish = 0;
    const uint8_t *bytes = (const uint8_t *)map.pData;
    memcpy(&center, bytes + (SIZE_ / 2) * map.RowPitch + (SIZE_ / 2) * 4, 4);
    memcpy(&corner, bytes + 2 * map.RowPitch + 2 * 4, 4);
    for (int y = 0; y < SIZE_; ++y)
        for (int x = 0; x < SIZE_; ++x) {
            uint32_t p; memcpy(&p, bytes + (size_t)y * map.RowPitch + x * 4, 4);
            red += p == 0xffff0000u; blueish += p == 0xff0000ffu;
        }
    ctx->Unmap(staging, 0);
    printf("center %08x, corner %08x, red pixels %u, blue pixels %u\n", center, corner, red, blueish);
    int ok = center == 0xffff0000u && corner == 0xff0000ffu;
    say(ok ? "PASS: Direct3D 10 drew the triangle on the GPU" : "FAIL: the picture is wrong");
    ctx->ClearState();
    ctx->Release(); dev->Release();
    say("shutdown: clean");
    return ok ? 0 : 1;
}

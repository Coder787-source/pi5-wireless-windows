/*
 * Pi5D3D.dll stand-in: picks which user-mode driver a process gets.
 *
 * Every process gets the original driver (Pi5D3D-base.dll) unless it was
 * started with PI5_MESA=1, which selects Mesa (pi5_d3d10.dll). Both are loaded
 * only from the folder this DLL lives in; the environment variable is a switch,
 * never a path, so it cannot be used to load anything else.
 */
#include <windows.h>

typedef HRESULT(APIENTRY *open_adapter)(void *);

static HMODULE backend(void)
{
    static HMODULE volatile loaded;
    if (loaded) return loaded;
    HMODULE self;
    WCHAR path[MAX_PATH], value[4];
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)(void *)backend, &self))
        return NULL;
    DWORD n = GetModuleFileNameW(self, path, MAX_PATH);
    if (!n || n >= MAX_PATH) return NULL;
    while (n && path[n - 1] != L'\\') n--;
    BOOL mesa = GetEnvironmentVariableW(L"PI5_MESA", value, 4) == 1 && value[0] == L'1';
    const WCHAR *name = mesa ? L"pi5_d3d10.dll" : L"Pi5D3D-base.dll";
    DWORD i = 0;
    for (; name[i] && n + i < MAX_PATH - 1; i++) path[n + i] = name[i];
    path[n + i] = 0;
    /* Reference kept for the life of the process: the runtime may unload and
     * reload this DLL while the driver still has threads. */
    HMODULE m = LoadLibraryExW(path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR |
                                           LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (m) loaded = m;
    return m;
}

static HRESULT forward(const char *name, void *args)
{
    HMODULE m = backend();
    open_adapter f = m ? (open_adapter)(void *)GetProcAddress(m, name) : NULL;
    return f ? f(args) : E_NOINTERFACE;
}

__declspec(dllexport) HRESULT APIENTRY OpenAdapter10(void *a) { return forward("OpenAdapter10", a); }
__declspec(dllexport) HRESULT APIENTRY OpenAdapter10_2(void *a) { return forward("OpenAdapter10_2", a); }

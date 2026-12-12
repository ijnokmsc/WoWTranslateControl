// dinput8_proxy.cpp — dinput8 转发代理（x64）
//
// 与 x86 版的差异：
//   x86 版用 __declspec(naked) + __asm { jmp [ptr] } 做零开销转发；
//   MSVC x64 不支持内联汇编，改为**普通函数转发**（x64 ABI 下多一层 call/ret，
//   但 DirectInput8Create 只在启动时调一次，性能无所谓，语义等价）。
// 真实 dinput8 路径：x64 进程的系统目录是 System32（不是 SysWOW64）。
//
// 依赖零：/MT 静态 CRT，不依赖 GS 的 MinGW 运行库。
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dinput.h>

// ============ 真实 dinput8 函数指针 ============
static HMODULE g_realDinput = NULL;

typedef HRESULT (WINAPI* PFN_DirectInput8Create)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
typedef HRESULT (WINAPI* PFN_DllGetClassObject)(REFCLSID, REFIID, LPVOID*);
typedef BOOL    (WINAPI* PFN_DllCanUnloadNow)(void);
typedef HRESULT (WINAPI* PFN_DllRegisterServer)(void);
typedef HRESULT (WINAPI* PFN_DllUnregisterServer)(void);

static PFN_DirectInput8Create  g_pDirectInput8Create = NULL;
static PFN_DllCanUnloadNow     g_pDllCanUnloadNow = NULL;
static PFN_DllGetClassObject   g_pDllGetClassObject = NULL;
static PFN_DllRegisterServer   g_pDllRegisterServer = NULL;
static PFN_DllUnregisterServer g_pDllUnregisterServer = NULL;

// ============ 转发导出（x64：普通函数，导出名由 .def 指定）============

extern "C" HRESULT WINAPI Stub_DirectInput8Create(HINSTANCE hinst, DWORD dwVersion,
                                                  REFIID riidltf, LPVOID* ppvOut, LPUNKNOWN punkOuter)
{
    if (!g_pDirectInput8Create) return E_FAIL;
    return g_pDirectInput8Create(hinst, dwVersion, riidltf, ppvOut, punkOuter);
}
extern "C" BOOL WINAPI Stub_DllCanUnloadNow(void)
{
    return g_pDllCanUnloadNow ? g_pDllCanUnloadNow() : S_FALSE;
}
extern "C" HRESULT WINAPI Stub_DllGetClassObject(REFCLSID rclsid, REFIID riid, LPVOID* ppv)
{
    return g_pDllGetClassObject ? g_pDllGetClassObject(rclsid, riid, ppv) : CLASS_E_CLASSNOTAVAILABLE;
}
extern "C" HRESULT WINAPI Stub_DllRegisterServer(void)
{
    return g_pDllRegisterServer ? g_pDllRegisterServer() : S_OK;
}
extern "C" HRESULT WINAPI Stub_DllUnregisterServer(void)
{
    return g_pDllUnregisterServer ? g_pDllUnregisterServer() : S_OK;
}

// ============ dlls.txt 引擎加载线程（与 x86 同款）============

static DWORD WINAPI LoaderThreadReal(LPVOID param)
{
    HMODULE hSelf = (HMODULE)param;
    wchar_t selfPath[MAX_PATH];
    if (!GetModuleFileNameW(hSelf, selfPath, MAX_PATH)) return 0;
    wchar_t* slash = wcsrchr(selfPath, L'\\');
    if (!slash) return 0;
    *slash = 0;
    wchar_t listPath[MAX_PATH];
    wcsncpy_s(listPath, MAX_PATH, selfPath, _TRUNCATE);
    wcsncat_s(listPath, MAX_PATH, L"\\dlls.txt", _TRUNCATE);

    HANDLE hFile = CreateFileW(listPath, GENERIC_READ, FILE_SHARE_READ, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hFile == INVALID_HANDLE_VALUE) return 0;
    char buf[4096];
    DWORD read = 0;
    if (!ReadFile(hFile, buf, sizeof(buf) - 1, &read, NULL)) { CloseHandle(hFile); return 0; }
    CloseHandle(hFile);
    buf[read] = 0;

    char line[MAX_PATH];
    int lineLen = 0;
    for (DWORD i = 0; i <= read; ++i)
    {
        char c = buf[i];
        if (c == '\n' || c == '\r' || i == read)
        {
            line[lineLen] = 0;
            if (lineLen > 0 && line[0] != '#')
            {
                wchar_t wline[MAX_PATH];
                if (MultiByteToWideChar(CP_UTF8, 0, line, -1, wline, MAX_PATH) > 0 ||
                    MultiByteToWideChar(CP_ACP, 0, line, -1, wline, MAX_PATH) > 0)
                {
                    LoadLibraryW(wline);
                }
            }
            lineLen = 0;
            if (i == read) break;
        }
        else if (lineLen < MAX_PATH - 1) line[lineLen++] = c;
    }
    return 0;
}

// ============ DllMain ============

BOOL WINAPI DllMain(HINSTANCE hSelf, DWORD reason, LPVOID)
{
    if (reason == DLL_PROCESS_ATTACH)
    {
        DisableThreadLibraryCalls(hSelf);
        // x64 进程：系统 dinput8 在 System32；按名加载会命中本代理，故用绝对路径。
        g_realDinput = LoadLibraryW(L"C:\\Windows\\System32\\dinput8.dll");
        if (g_realDinput)
        {
            g_pDirectInput8Create  = (PFN_DirectInput8Create)GetProcAddress(g_realDinput, "DirectInput8Create");
            g_pDllCanUnloadNow     = (PFN_DllCanUnloadNow)GetProcAddress(g_realDinput, "DllCanUnloadNow");
            g_pDllGetClassObject   = (PFN_DllGetClassObject)GetProcAddress(g_realDinput, "DllGetClassObject");
            g_pDllRegisterServer   = (PFN_DllRegisterServer)GetProcAddress(g_realDinput, "DllRegisterServer");
            g_pDllUnregisterServer = (PFN_DllUnregisterServer)GetProcAddress(g_realDinput, "DllUnregisterServer");
        }
        CreateThread(NULL, 0, LoaderThreadReal, (LPVOID)hSelf, 0, NULL);
    }
    return TRUE;
}

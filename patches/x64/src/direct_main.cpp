// direct_main.cpp — WoWTranslateDirect.dll 入口（x64 完整版：驱动注入全护栏）
//
// 目标客户端：Wow_HourOfTwilight.exe（x64, imagebase 0x140000000, HourOfTwilight）
// 符号来源：IDA MCP 静态分析（2026-12-12），见 .workbuddy/memory/2026-12-12.md
//
// 机制：
//   1. init 线程 sleep 3s → 画像校验（模块基址 + lua_gettop 序言签名）→ 14B inline hook；
//   2. detour（MASM）捕获 L → 全局 L 门禁（qword_1414A5910 == s_context）→ luaL_register 注册 8 函数；
//   3. 驱动 Lua 注入：FrameScript_Execute（sub_1400EEBD0）在主线程浅栈窗口执行 WTC chunk；
//   4. 全套 x86 v45 护栏：全局 L 门禁 / 活性确认 / 同址复用检测 / 重入保护 / 500ms 节流 /
//      门禁探针 / 状态切换重配置 / WTC_DRIVER_OK 回报 / 心跳。
//
// x64 结构差异（IDA 实测，非源码推断）：
//   L+0x18 = top（QWORD）, L+0x20 = base, L+0x28 = G, L+0x80 = globals TValue
//   TValue = 24B（tt@+8, value@+0/+16）—— 手工压栈 24B（x86 是 16B）
//
// FrameScript_Execute 签名（x64）：(const char* source, const char* chunkname, const char* taint)
//   内部自己 strlen(source)；chunkname 传代码指针（客户端同款，错误消息格式化不会 AV）。
#include "wt_common.h"
#include "translator.h"
#include "driver_lua.h"
#include "json.hpp"
using json = nlohmann::json;

// ==================== x64 客户端画像 ====================

struct LuaAddr { uintptr_t va; const char* name; const BYTE* sig; int sigLen; };

// lua_gettop 序言 14B（IDA 0x1400F6590 实测，find_bytes 唯一命中）
static const BYTE kSigGetTop[14] = {
    0x48,0x8B,0x51,0x18, 0x48,0xB8,
    0xAB,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0x2A
};
// lua_pushlstring 序言 16B（v52 反编译验证：(L,s,len) luaS_newlstr+压栈）
static const BYTE kSigPushLStr[16] = {
    0x40,0x53,0x55,0x56,0x57, 0x48,0x83,0xEC,0x28,
    0x4C,0x8B,0x49,0x28, 0x49,0x8B,0xF0
};
// lua_getfield 序言 16B（v52 反编译验证：index2adr+strlen(r8)+luaS_newlstr+gettable）
static const BYTE kSigGetField[16] = {
    0x48,0x89,0x5C,0x24,0x08, 0x48,0x89,0x74,0x24,0x10, 0x57,
    0x48,0x83,0xEC,0x40, 0x49
};
// luaL_register 0x1400F8DE0 全函数仅 8B：xor r9d,r9d; jmp luaL_openlib（3参薄包装）。
// v53 实测运行时字节确认（v52 的 kSigLRegister 取自错误换算地址，已废弃）。
static const BYTE kSigLRegister[16] = {
    0x45,0x33,0xC9, 0xE9,0x18,0xFC,0xFF,0xFF,
    0xCC,0xCC,0xCC,0xCC,0xCC,0xCC,0xCC,0xCC
};

// IDA 已定位的 API。
// v52 重要勘误（0xC0000005 read 0x118 根因）：
//   0x1400F6430 原误标 lua_pushstring —— 实际是 lua_getfield(L, idx, k)，
//   字符串在第 3 参(r8)、strlen 对 r8 调用；按 2 参调用时 r8 是垃圾 → strlen(垃圾) 崩溃。
//   真 lua_pushlstring = 0x1400F6D10（用 len 参，无 strlen）。
//   0x1400F7060 是 lua_rawgeti(L, idx, int n)（键在 r8 是整数，不是栈顶值）。
//   0x1400F5CC0 实际是 lua_concat(L, n)（未使用，仅备注）。
//   0x1400F79A0 lua_type / 0x1400F7640 settop / 0x1400F7820 tolstring /
//   0x1400F78C0 tonumber / 0x1400F8DE0 luaL_register 均已反编译验证正确。
static const LuaAddr kAddrs[] = {
    { 0x1400F6590, "lua_gettop",        kSigGetTop, 14 },
    { 0x1400F7640, "lua_settop",        nullptr, 0 },
    { 0x1400F79A0, "lua_type",          nullptr, 0 },
    { 0x1400F7820, "lua_tolstring",     nullptr, 0 },
    { 0x1400F78C0, "lua_tonumber",      nullptr, 0 },
    { 0x1400F6D10, "lua_pushlstring",   kSigPushLStr, 16 },
    { 0x1400F6430, "lua_getfield",      kSigGetField, 16 },
    { 0x1400F5E60, "lua_pushinteger",   nullptr, 0 },   // 未使用/未验证
    { 0x1400F5CC0, "lua_pushboolean",   nullptr, 0 },   // 实为 lua_concat，勿用！
    { 0x1400F6B50, "lua_pushcclosure",  nullptr, 0 },   // 未使用/未验证
    { 0x1400F8DE0, "luaL_register",     kSigLRegister, 16 },
    { 0x1400F83A0, "luaL_error",        nullptr, 0 },
    { 0x1400F8680, "luaL_loadbuffer",   nullptr, 0 },
    { 0x1400F6A80, "lua_pcall",         nullptr, 0 },
    { 0x1400F7060, "lua_rawgeti",       nullptr, 0 },   // 键是 r8 整数，非栈顶
    { 0x1400EEBD0, "FrameScript_Execute", nullptr, 0 },
};
static const int kAddrCount = sizeof(kAddrs) / sizeof(kAddrs[0]);

struct ClientProfile
{
    const char* name;
    uintptr_t   base;
    uintptr_t   globalLPtr;  // 全局 lua_State* 存放地址 = qword_1414A5910 (s_context)
    uintptr_t   errHandler;  // registry 错误处理器引用（dword_1414227C8）
    const char* exeMd5Head;
};
static const ClientProfile kProfile = {
    "hot-x64", 0x140000000, 0x1414A5910, 0x1414227C8, nullptr
};

// ASLR 重定位偏移：运行时实际基址 - 画像 imagebase(0x140000000)。
// 所有 kAddrs[].va / kProfile 里的绝对 VA 都必须加这个 delta 才是运行时地址。
static uintptr_t g_rebaseDelta = 0;

static uintptr_t Rebase(uintptr_t va) { return va + g_rebaseDelta; }

static uintptr_t VaOf(const char* name)
{
    for (int i = 0; i < kAddrCount; ++i)
        if (strcmp(kAddrs[i].name, name) == 0) return Rebase(kAddrs[i].va);
    return 0;
}

// ==================== Lua API typedef（x64 ABI）====================

typedef struct lua_State lua_State;
typedef int (*lua_CFunction)(lua_State*);
struct luaL_Reg { const char* name; lua_CFunction func; };

typedef int          (*fn_lua_gettop)(lua_State*);
typedef void         (*fn_lua_settop)(lua_State*, int);
typedef int          (*fn_lua_type)(lua_State*, int);
typedef const char*  (*fn_lua_tolstring)(lua_State*, int, size_t*);
typedef double       (*fn_lua_tonumber)(lua_State*, int);
typedef void         (*fn_lua_pushlstring)(lua_State*, const char*, size_t);
typedef void         (*fn_lua_getfield)(lua_State*, int, const char*);
typedef void         (*fn_lua_pushinteger)(lua_State*, long long);
typedef void         (*fn_lua_pushboolean)(lua_State*, int);
typedef void         (*fn_lua_pushcclosure)(lua_State*, lua_CFunction, int);
typedef void         (*fn_luaL_register)(lua_State*, const char*, const luaL_Reg*);
typedef void         (*fn_FrameScript_Execute)(const char*, const char*, const char*);

static fn_lua_gettop        p_gettop;
static fn_lua_settop        p_settop;
static fn_lua_type          p_type;
static fn_lua_tolstring     p_tolstring;
static fn_lua_tonumber      p_tonumber;
static fn_lua_pushlstring   p_pushlstring;
static fn_lua_getfield      p_getfield;
static fn_lua_pushinteger   p_pushinteger;
static fn_lua_pushboolean   p_pushboolean;
static fn_lua_pushcclosure  p_pushcclosure;
static fn_luaL_register     p_luaL_register;
static fn_FrameScript_Execute p_Execute;

// ==================== hook 状态 ====================

extern "C" void Detour_GetTop(void);
extern "C" void OnGetTop(lua_State* L);
extern "C" void* g_pTrampoline;

static BYTE  g_origBytes[14];
static BYTE  g_trampoline[32];
static BYTE* g_hookTarget = NULL;
static volatile LONG g_hookInstalled = 0;
static HMODULE g_hSelfModule = NULL;

// 关键：detour 内部查询栈深必须走 trampoline 调原始 lua_gettop，
// 不能调 p_gettop（那是 hooked 地址，会递归触发 detour → 栈溢出 0xC00000FD）。
// x86 版对应写法：((fn_lua_gettop)g_pTrampoline)(L)。
static int OrigGetTop(lua_State* L)
{
    return ((fn_lua_gettop)g_pTrampoline)(L);
}

// ==================== 日志辅助 ====================

static std::string HexStr(const BYTE* p, int n)
{
    static const char* h = "0123456789ABCDEF";
    std::string s;
    for (int i = 0; i < n; ++i) { s += h[(p[i] >> 4) & 0xF]; s += h[p[i] & 0xF]; s += ' '; }
    return s;
}

// ==================== Lua C 函数（SEH 外壳 + impl，C2712）====================

static int PushResult(lua_State* L, const std::string& s)
{
    p_pushlstring(L, s.c_str(), s.size());
    return 1;
}
#define LUA_TNUMBER 3
#define LUA_TSTRING 4
#define WT_NOINLINE __declspec(noinline)

static volatile LONG g_driverReported = 0;

WT_NOINLINE static int L_Version_impl(lua_State* L)
{ return PushResult(L, "WoWTranslateDirect 4.0.0-x64 by ijnokmsc"); }
WT_NOINLINE static int L_Version(lua_State* L)
{ __try { return L_Version_impl(L); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }

WT_NOINLINE static int L_GetLastError_impl(lua_State* L)
{ return PushResult(L, wt::Translator::Inst().GetLastErrorUtf8()); }
WT_NOINLINE static int L_GetLastError(lua_State* L)
{ __try { return L_GetLastError_impl(L); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }

WT_NOINLINE static int L_Status_impl(lua_State* L)
{ return PushResult(L, wt::Translator::Inst().StatusJsonUtf8()); }
WT_NOINLINE static int L_Status(lua_State* L)
{ __try { return L_Status_impl(L); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }

WT_NOINLINE static int L_Configure_impl(lua_State* L)
{
    const char* raw = (p_type(L, 1) == LUA_TSTRING) ? p_tolstring(L, 1, NULL) : NULL;
    return PushResult(L, wt::Translator::Inst().Configure(raw ? raw : ""));
}
WT_NOINLINE static int L_Configure(lua_State* L)
{ __try { return L_Configure_impl(L); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }

WT_NOINLINE static int L_Translate_impl(lua_State* L)
{
    const char* raw  = (p_type(L, 1) == LUA_TSTRING) ? p_tolstring(L, 1, NULL) : "";
    const char* from = (p_type(L, 2) == LUA_TSTRING) ? p_tolstring(L, 2, NULL) : "zh";
    const char* to   = (p_type(L, 3) == LUA_TSTRING) ? p_tolstring(L, 3, NULL) : "en";
    std::string idStr;
    if (p_type(L, 4) == LUA_TSTRING)
    {
        const char* s = p_tolstring(L, 4, NULL);
        if (s && *s) idStr = s;
    }
    if (idStr.empty())
    {
        double n = (p_type(L, 4) == LUA_TNUMBER || p_type(L, 4) == LUA_TSTRING) ? p_tonumber(L, 4) : 0.0;
        char b[32]; _snprintf(b, sizeof(b), "%.0f", n); idStr = b;
    }
    std::string text = raw ? raw : "";
    if (!text.empty() && !wt::IsUtf8(text)) text = wt::GbkToUtf8(text);
    std::string err;
    if (!wt::Translator::Inst().Queue(idStr, text, from ? from : "zh", to ? to : "en", err))
    { WT_LOG_ERROR("Translate queue failed: " + err); return PushResult(L, "error|" + err); }
    return PushResult(L, "ok");
}
WT_NOINLINE static int L_Translate(lua_State* L)
{ __try { return L_Translate_impl(L); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }

WT_NOINLINE static int L_Poll_impl(lua_State* L)
{
    std::string id, trans, err, orig;
    if (!wt::Translator::Inst().Poll(id, trans, err, orig)) return PushResult(L, "");
    std::string out = "{\"id\":\"" + id + "\",\"translation\":\"" + wt::JsonEscapeRaw(trans) +
                      "\",\"error\":\"" + wt::JsonEscapeRaw(err) +
                      "\",\"orig\":\"" + wt::JsonEscapeRaw(orig) + "\"}";
    return PushResult(L, out);
}
WT_NOINLINE static int L_Poll(lua_State* L)
{ __try { return L_Poll_impl(L); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }

WT_NOINLINE static int L_PendingCount_impl(lua_State* L)
{
    char b[16]; _snprintf(b, sizeof(b), "%d", wt::Translator::Inst().PendingCount());
    return PushResult(L, b);
}
WT_NOINLINE static int L_PendingCount(lua_State* L)
{ __try { return L_PendingCount_impl(L); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }

WT_NOINLINE static int L_Diag_impl(lua_State* L)
{
    if (p_type(L, 1) == LUA_TSTRING)
    {
        const char* msg = p_tolstring(L, 1, NULL);
        std::string m = msg ? msg : "";
        if (m == "WTC_DRIVER_OK") InterlockedExchange(&g_driverReported, 1);
        WT_LOG_INFO("diag: " + m);
        return PushResult(L, "ok");
    }
    return PushResult(L, "WoWTranslateDirect x64: hook=active, registered=1");
}
WT_NOINLINE static int L_Diag(lua_State* L)
{ __try { return L_Diag_impl(L); } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; } }

static luaL_Reg g_regs[] = {
    { "WoWTranslate_Version",      L_Version },
    { "WoWTranslate_GetLastError", L_GetLastError },
    { "WoWTranslate_Status",       L_Status },
    { "WoWTranslate_Configure",    L_Configure },
    { "WoWTranslate_Translate",    L_Translate },
    { "WoWTranslate_Poll",         L_Poll },
    { "WoWTranslate_PendingCount", L_PendingCount },
    { "WoWTranslate_Diag",         L_Diag },
    { NULL, NULL },
};

// ==================== 注册（luaL_register 一步，x64 无函数指针白名单）====================

static volatile LONG g_ttA_ver = -1;
static volatile LONG g_regDepth0 = -1;
static volatile LONG g_regDepthAfter = -1;

// x64 VisibilityTT：读回校验纯属诊断（x86 v13 定案：写端可信，读回不阻止注册）。
// 手工压 globals TValue + rawget 的写法在 x64 上会破坏栈/触发堆崩溃（实测 0xC0000005
// @ ntdll RtlAllocateHeap），且读回值本就不影响功能——直接返回哨兵 6（LUA_TFUNCTION），
// 保留探针/日志接口形状但不碰 Lua 栈。
static int VisibilityTT(lua_State* L)
{
    (void)L;
    return 6;  // LUA_TFUNCTION sentinel: readback is diagnostic-only, skip unsafe stack probe
}

static int TryRegisterCore(lua_State* L)
{
    int depth0 = OrigGetTop(L);
    __try
    {
        int gtTT = *(int*)((BYTE*)L + 0x80 + 8);
        if ((gtTT & 0x1F) != 5) return 4;
        p_luaL_register(L, "_G", g_regs);
        int depthAfter = OrigGetTop(L);
        // luaL_register/luaL_openlib 把模块表留在栈顶（净 +1）——这是标准行为，不是失败。
        // 对齐 x86 v13 决策：写端可信，栈差异仅作诊断，恢复栈后完成注册。
        g_regDepth0 = depth0;
        g_regDepthAfter = depthAfter;
        if (depthAfter < depth0 || depthAfter > depth0 + 1)
        {
            p_settop(L, depth0);
            return 2;
        }
        p_settop(L, depth0);   // 弹出 luaL_register 留下的模块表
        g_ttA_ver = VisibilityTT(L);
        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return 1; }
}

static int TryRegister(lua_State* L)
{
    int rc = TryRegisterCore(L);
    char buf[220];
    _snprintf(buf, sizeof(buf), "register attempt rc=%d tt_readback=%d depth=%d->%d",
              rc, (int)g_ttA_ver, (int)g_regDepth0, (int)g_regDepthAfter);
    if (rc == 0) WT_LOG_INFO(buf); else WT_LOG_ERROR(buf);
    return rc;
}

// ==================== 显示/外发配置 + 驱动块组装 ====================

static std::string g_displayMode   = "replace";
static std::string g_displayPrefix = "[译]";
static std::string g_outgoingMode  = "off";
static int         g_outTimeout    = 25;
static std::string g_outFilter;
static std::string g_outOff;
static double      g_customColorR = -1.0, g_customColorG = -1.0, g_customColorB = -1.0;
static std::string g_driverChunk;

static void ApplyDisplayKeys(const json& disp)
{
    if (disp.contains("displayMode") && disp["displayMode"].is_string())
        g_displayMode = disp["displayMode"].get<std::string>();
    if (disp.contains("displayPrefix") && disp["displayPrefix"].is_string())
        g_displayPrefix = disp["displayPrefix"].get<std::string>();
    if (g_displayMode != "replace" && g_displayMode != "both") g_displayMode = "replace";
    if (disp.contains("outgoingMode") && disp["outgoingMode"].is_string())
        g_outgoingMode = disp["outgoingMode"].get<std::string>();
    if (g_outgoingMode != "off" && g_outgoingMode != "replace" && g_outgoingMode != "both")
        g_outgoingMode = "off";
    if (disp.contains("outTimeout") && disp["outTimeout"].is_number())
        g_outTimeout = (std::max)(5, (std::min)(60, disp["outTimeout"].get<int>()));
    if (disp.contains("outFilter") && disp["outFilter"].is_string())
        g_outFilter = disp["outFilter"].get<std::string>();
    if (disp.contains("outOff") && disp["outOff"].is_string())
        g_outOff = disp["outOff"].get<std::string>();
    if (disp.contains("customR") && disp["customR"].is_number())
        g_customColorR = (std::max)(-1.0, (std::min)(1.0, disp["customR"].get<double>()));
    if (disp.contains("customG") && disp["customG"].is_number())
        g_customColorG = (std::max)(-1.0, (std::min)(1.0, disp["customG"].get<double>()));
    if (disp.contains("customB") && disp["customB"].is_number())
        g_customColorB = (std::max)(-1.0, (std::min)(1.0, disp["customB"].get<double>()));
    if (disp.contains("log") && disp["log"].is_boolean())
        wt::wtSetLogEnabled(disp["log"].get<bool>());
}

static void RebuildDriverChunk()
{
    g_driverChunk = std::string("WTC={displayMode='") + wt::LuaEscape(g_displayMode) +
        "',prefix='" + wt::LuaEscape(g_displayPrefix) +
        "',outgoing='" + wt::LuaEscape(g_outgoingMode) +
        "',outTimeout=" + std::to_string(g_outTimeout) +
        ",outfilter='" + wt::LuaEscape(g_outFilter) +
        "',outoff='" + wt::LuaEscape(g_outOff) +
        "',customR=" + std::to_string(g_customColorR) +
        ",customG=" + std::to_string(g_customColorG) +
        ",customB=" + std::to_string(g_customColorB) + "}\n" +
        wt::DriverLuaCode();

    // dump 配置行前缀（到第一个 } 为止），便于定位 Lua 语法错误
    size_t brace = g_driverChunk.find('}');
    if (brace != std::string::npos)
        WT_LOG_INFO("driver chunk config: " + g_driverChunk.substr(0, brace + 1));
}

static void RefreshDriverConfig()
{
    char path[MAX_PATH];
    if (!g_hSelfModule || !GetModuleFileNameA(g_hSelfModule, path, MAX_PATH)) return;
    char* slash = strrchr(path, '\\'); if (slash) *slash = 0;
    std::string cfg = std::string(path) + "\\WoWTranslateDirect.json";
    HANDLE h = CreateFileA(cfg.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[4096] = { 0 }; DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL); CloseHandle(h);
    if (!rd) return;
    try { json disp = json::parse(std::string(buf, rd)); ApplyDisplayKeys(disp); RebuildDriverChunk();
          WT_LOG_INFO("config reloaded on state switch: mode=" + g_displayMode); }
    catch (...) { }
}

// ==================== 注入状态机（全套护栏）====================

static lua_State* volatile g_globalL = NULL;
static lua_State* volatile g_confirmedL = NULL;
static lua_State* volatile g_seenGlobalL = NULL;
static volatile LONG g_registerDone = 0;
static uintptr_t     g_regGt = 0;
static volatile LONG g_gettopCalls = 0;
static volatile LONG g_apiProbeCount = 0;
static volatile LONG g_attemptCount = 0;
static volatile LONG g_driverDone = 0;
static volatile LONG g_driverBusy = 0;
static volatile LONG g_driverAttempts = 0;
static volatile DWORD g_driverNextTick = 0;
static volatile LONG g_gateLogCount = 0;
static volatile LONG g_injectDepthSkips = 0;
#define DRIVER_MAX_ATTEMPTS 600

static bool ApiPresentOnState(lua_State* L);
static void ForceReregister(const char* why);

static int ExecChunkInner()
{
    __try
    {
        // chunkname 必须短：IDA 确认 FrameScript_Execute = luaL_loadbuffer(L,source,strlen(source),chunkname)。
        // FrameScript_Execute 实际返回 void（wowdecomp 源码 + IDA 确认），旧 typedef 按 int 收
        // → rc 是 RAX 残留垃圾值，rc==-2 的 SEH 判定可能被垃圾误触发。
        p_Execute(g_driverChunk.c_str(), "@WTC_driver.lua", NULL);
        return 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return -2; }
}

static int ExecuteDriverChunk()
{
    // v50-x64 插桩：前后日志定位死点（上次实测 p_Execute 之后一行日志都没有）
    char pre[80];
    _snprintf(pre, sizeof(pre), "inject: calling FrameScript_Execute (len=%d)",
              (int)g_driverChunk.size());
    WT_LOG_INFO(pre);
    int rc = ExecChunkInner();
    WT_LOG_INFO(rc == 0 ? "inject: FrameScript_Execute returned OK"
                        : "inject: FrameScript_Execute SEH rc=-2");
    return rc;
}

// v52-x64：门禁/阶段标记裸读（SEH 保护）。纯 POD，__try 内禁 std::string（C2712）。
// v52 修正：原写法 = 手工压 G TValue + pushstring + rawget。三个前提全错：
//   1) 0x1400F6430 是 lua_getfield 不是 pushstring，按 2 参调用 r8=垃圾 → strlen 崩溃
//      （WowClient_crash.log 反复 0xC0000005 read 0x118 的根因）；
//   2) 0x1400F7060 是 lua_rawgeti（键= r8 整数），不是 rawget；
//   3) 手工压 TValue 不做 checkstack（R6 同型崩溃教训）。
// 新写法：lua_getfield(L, LUA_GLOBALSINDEX=-10002, key) —— index2adr 反编译确认
//   -10002 → L+0x80 (l_gt)，标准伪索引可用；结果压栈，无手工栈操作。
WT_NOINLINE static bool ReadGateProbeSafe(lua_State* L, char* out, int outLen)
{
    out[0] = 0;
    __try
    {
        if (!p_getfield || !p_tolstring || !p_settop) return false;
        int d0 = OrigGetTop(L);
        p_getfield(L, -10002, "WTC_GATE_INFO");   // globals["WTC_GATE_INFO"] 压栈
        const char* gate = p_tolstring(L, -1, NULL);
        if (gate && *gate) _snprintf(out, outLen, "%s", gate);
        while (OrigGetTop(L) > d0) p_settop(L, -2);
        return out[0] != 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static void TryInjectDriver(lua_State* L)
{
    if (g_driverDone) return;
    if (InterlockedCompareExchange(&g_driverBusy, 1, 0) != 0) return;
    DWORD now = GetTickCount();
    if (now < g_driverNextTick) { InterlockedExchange(&g_driverBusy, 0); return; }
    InterlockedExchange(&g_driverNextTick, now + 500);

    int depth = OrigGetTop(L);
    if (depth > 3)
    {
        InterlockedExchange(&g_driverBusy, 0);
        LONG sk = InterlockedIncrement(&g_injectDepthSkips);
        if (sk % 200 == 1)
        {
            char b[128]; _snprintf(b, sizeof(b),
                "inject: waiting shallow stack (depth>3 skipped %d times)", (int)sk);
            WT_LOG_INFO(b);
        }
        return;
    }

    InterlockedExchange(&g_driverReported, 0);
    if (g_regGt && !ApiPresentOnState(L))
    {
        InterlockedExchange(&g_driverBusy, 0);
        ForceReregister("api globals missing before inject");
        return;
    }
    int rc = ExecuteDriverChunk();
    char b[160];
    if (rc == -2)
    {
        InterlockedExchange(&g_driverDone, 1); InterlockedExchange(&g_driverBusy, 0);
        _snprintf(b, sizeof(b), "driver inject SEH rc=-2 attempt=%d - stopped",
                  (int)g_driverAttempts + 1);
        WT_LOG_ERROR(b); return;
    }

    // v50-x64：chunk 执行期已不调 Diag，驱动结果经 WTC_GATE_INFO 标记回报。
    // 裸读标记（SEH 保护）→ st5:MAIN_OK 视为加载成功。
    char gb[280]; gb[0] = 0;
    bool rbHit = ReadGateProbeSafe(L, gb, sizeof(gb));
    WT_LOG_INFO(rbHit ? (std::string("inject: probe hit: ") + gb)
                      : std::string("inject: probe empty or fault"));
    if (strncmp(gb, "st5:MAIN_OK", 11) == 0)
        InterlockedExchange(&g_driverReported, 1);

    if (g_driverReported)
    {
        InterlockedExchange(&g_driverDone, 1); InterlockedExchange(&g_driverBusy, 0);
        _snprintf(b, sizeof(b), "driver lua loaded OK (attempt=%d chunkLen=%d)",
                  (int)g_driverAttempts + 1, (int)g_driverChunk.size());
        WT_LOG_INFO(b); return;
    }

    if (gb[0] && g_gateLogCount < 6)
    {
        ++g_gateLogCount;
        char g2[300]; _snprintf(g2, sizeof(g2), "diag: WTC_GATE miss#%d %s",
                                (int)g_gateLogCount, gb);
        WT_LOG_INFO(g2);
    }
    InterlockedExchange(&g_driverBusy, 0);
    LONG n = InterlockedIncrement(&g_driverAttempts);
    if (n == 1 || n % 40 == 0)
    {
        _snprintf(b, sizeof(b), "driver not ready yet, attempt=%d", (int)n);
        WT_LOG_INFO(b);
    }
    if (n >= DRIVER_MAX_ATTEMPTS)
    {
        InterlockedExchange(&g_driverDone, 1);
        WT_LOG_ERROR("driver inject gave up after max attempts (FrameXML never ready?)");
    }
}

// v53.2：R8 时 VisibilityTT 改哨兵 6 后本检查恒 true，防护失效。
// R10 实测：登录期同一 L 的 _G 内容被客户端清掉（gt 指针不变），驱动 chunk
// 一直 api-missing。现用已验证的 getfield(-10002) 伪索引做真实存在性检查。
static bool ApiPresentOnState(lua_State* L)
{
    if (!p_getfield || !p_type || !p_settop) return true;
    __try
    {
        p_getfield(L, -10002, "WoWTranslate_Diag");
        int tt = p_type(L, -1);
        p_settop(L, -2);
        return tt == 6;   // LUA_TFUNCTION
    }
    __except (EXCEPTION_EXECUTE_HANDLER) { return true; }
}

static void ForceReregister(const char* why)
{
    char b[160];
    _snprintf(b, sizeof(b), "state replaced under same L: %s -> full re-register", why);
    WT_LOG_INFO(b);
    InterlockedExchange(&g_registerDone, 0);
    g_globalL = NULL;
    InterlockedExchange(&g_driverDone, 0);
    InterlockedExchange(&g_driverAttempts, 0);
    InterlockedExchange(&g_attemptCount, 0);
    InterlockedExchange(&g_gateLogCount, 0);
    InterlockedExchange(&g_injectDepthSkips, 0);
    InterlockedExchange(&g_apiProbeCount, 0);
    g_seenGlobalL = NULL; g_confirmedL = NULL; g_regGt = 0;
}

extern "C" void OnGetTop(lua_State* L)
{
    if (!L) return;
    InterlockedIncrement(&g_gettopCalls);

    lua_State* cur = *(lua_State**)(Rebase(kProfile.globalLPtr));
    if (!cur) return;

    if (g_registerDone && L == g_globalL)
    {
        if (cur == L)
        {
            uintptr_t gtNow = *(uintptr_t*)((BYTE*)L + 0x80);
            if (g_regGt && gtNow != g_regGt)
            { ForceReregister("gt pointer changed under same L"); return; }
            if (g_driverDone && InterlockedIncrement(&g_apiProbeCount) >= 1000)
            {
                InterlockedExchange(&g_apiProbeCount, 0);
                if (!ApiPresentOnState(L))
                { ForceReregister("api globals missing under same L"); return; }
            }
            if (!g_driverDone && !g_driverChunk.empty() && p_Execute)
                TryInjectDriver(L);
        }
        return;
    }

    if (L != cur) return;

    if (cur != g_seenGlobalL)
    {
        g_seenGlobalL = cur;
        char b[96];
        _snprintf(b, sizeof(b), "global L switched: 0x%016llX",
                  (unsigned long long)(uintptr_t)cur);
        WT_LOG_INFO(b);
        InterlockedExchange(&g_driverDone, 0);
        InterlockedExchange(&g_driverAttempts, 0);
        InterlockedExchange(&g_gateLogCount, 0);
        InterlockedExchange(&g_injectDepthSkips, 0);
        InterlockedExchange(&g_apiProbeCount, 0);
        RefreshDriverConfig();
    }

    int depth = OrigGetTop(L);

    if (L != g_confirmedL)
    {
        if (depth <= 0) return;
        g_confirmedL = L;
        InterlockedExchange(&g_attemptCount, 0);
        char b[128];
        _snprintf(b, sizeof(b), "L confirmed alive: L=0x%016llX depth=%d",
                  (unsigned long long)(uintptr_t)L, depth);
        WT_LOG_INFO(b);
        if (depth > 3) return;
    }
    else if (depth <= 0 || depth > 3)
    {
        // v53.2 诊断：R10 进世界后日志静默 —— 记录 skip 频率弄清注入窗口是否还出现
        LONG sk = InterlockedIncrement(&g_injectDepthSkips);
        if (sk == 1 || sk % 60 == 0)
        {
            char sb[120];
            _snprintf(sb, sizeof(sb), "inject skip: shallow-stack wait #%d depth=%d",
                      (int)sk, depth);
            WT_LOG_INFO(sb);
        }
        return;
    }

    LONG n = InterlockedIncrement(&g_attemptCount);
    if (n > 64)
    {
        if (!g_registerDone)
        {
            WT_LOG_ERROR("give up registering this global L after 64 attempts");
            g_globalL = L; InterlockedExchange(&g_registerDone, 1);
        }
        return;
    }

    int rc = TryRegister(L);
    if (rc == 0)
    {
        g_globalL = L;
        g_regGt = *(uintptr_t*)((BYTE*)L + 0x80);
        InterlockedExchange(&g_registerDone, 1);
        char b[200];
        _snprintf(b, sizeof(b),
                  "WoWTranslate_* registered (L=0x%016llX path=luaL_register depth=%d readback_tt=%d)",
                  (unsigned long long)(uintptr_t)L, depth, (int)g_ttA_ver);
        WT_LOG_INFO(b);
        TryInjectDriver(L);
    }
}

// ==================== hook 安装（14 字节绝对跳转）====================

extern "C" void* g_pTrampoline = (void*)g_trampoline;

static bool InstallHook()
{
    memcpy(g_trampoline, g_origBytes, 14);
    g_trampoline[14] = 0xFF; g_trampoline[15] = 0x25;
    *(DWORD*)(g_trampoline + 16) = 0;
    *(uintptr_t*)(g_trampoline + 20) = (uintptr_t)g_hookTarget + 14;

    DWORD old = 0;
    if (!VirtualProtect(g_trampoline, sizeof(g_trampoline), PAGE_EXECUTE_READWRITE, &old))
    { WT_LOG_ERROR("VirtualProtect trampoline failed"); return false; }
    if (!VirtualProtect(g_hookTarget, 16, PAGE_EXECUTE_READWRITE, &old))
    { WT_LOG_ERROR("VirtualProtect target failed"); return false; }

    g_hookTarget[0] = 0xFF; g_hookTarget[1] = 0x25;
    *(DWORD*)(g_hookTarget + 2) = 0;
    *(uintptr_t*)(g_hookTarget + 6) = (uintptr_t)&Detour_GetTop;

    DWORD tmp = 0;
    VirtualProtect(g_hookTarget, 16, old, &tmp);
    FlushInstructionCache(GetCurrentProcess(), g_hookTarget, 16);
    InterlockedExchange(&g_hookInstalled, 1);
    return true;
}

// ==================== init 线程 ====================

static std::string Fingerprint()
{
    char path[MAX_PATH] = { 0 };
    GetModuleFileNameA(NULL, path, MAX_PATH);
    unsigned long long size = 0;
    std::string md5;
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE)
    {
        LARGE_INTEGER sz; if (GetFileSizeEx(h, &sz)) size = (unsigned long long)sz.QuadPart;
        static BYTE head[64 * 1024]; DWORD rd = 0;
        if (ReadFile(h, head, sizeof(head), &rd, NULL) && rd > 0)
        {
            BYTE digest[16];
            if (wt::Md5(head, rd, digest)) md5 = HexStr(digest, 16);
        }
        CloseHandle(h);
    }
    char b[400];
    _snprintf(b, sizeof(b), "client fingerprint: size=%llu md5[64K]=%s exe=%s",
              size, md5.c_str(), path);
    return b;
}

// v53.1：放行客户端 C 函数指针校验器（R10 Fatal "Invalid function pointer" 根因）。
// 魔改 luaD_precall（exe+0x196320 反编译确认）在调用任何 C closure 前校验
// fn ∈ [exe .text lo, hi)，越界即 Fatal。lo/hi 是惰性初始化全局（仅当为 0 时
// 由 exe+0x195A30 解析 PE .text 节计算一次）；我们主动触发初始化后把区间扩到
// 同时覆盖 exe .text 与本 DLL PE 镜像，此后惰性逻辑永不重算。纯数据 patch，
// 零代码改动；校验器返回值（hi）经抽查各调用点均被丢弃，语义无影响。
typedef __int64 (*fn_ValidateRangeInit)(void);

// 内层：纯 POD + SEH（C2712：SEH 函数内禁带析构对象）
WT_NOINLINE static bool InitValidatorRangeSafe(fn_ValidateRangeInit init)
{
    __try { init(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool UnlockFnPtrValidator()
{
    typedef __int64 (*fn_ValidateRangeInit)(void);
    fn_ValidateRangeInit init = (fn_ValidateRangeInit)Rebase(0x140195A30);
    volatile DWORD64* pLo = (volatile DWORD64*)Rebase(0x1414CF430);
    volatile DWORD64* pHi = (volatile DWORD64*)Rebase(0x1414CF438);
    if (!init || !pLo || !pHi) return false;
    if (!InitValidatorRangeSafe(init)) return false;
    DWORD64 lo = *pLo, hi = *pHi;
    if (!lo || !hi) return false;

    HMODULE hSelf = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)&UnlockFnPtrValidator, &hSelf))
        return false;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)hSelf;
    IMAGE_NT_HEADERS* nt = (IMAGE_NT_HEADERS*)((BYTE*)hSelf + dos->e_lfanew);
    DWORD64 dllLo = (DWORD64)hSelf;
    DWORD64 dllHi = dllLo + nt->OptionalHeader.SizeOfImage;

    DWORD64 newLo = (lo < dllLo) ? lo : dllLo;
    DWORD64 newHi = (hi > dllHi) ? hi : dllHi;
    *pLo = newLo;
    *pHi = newHi;
    char b[200];
    _snprintf(b, sizeof(b),
              "fnptr validator widened: [%016llX,%016llX) -> [%016llX,%016llX)",
              lo, hi, newLo, newHi);
    WT_LOG_INFO(b);
    return true;
}

static bool VerifyAddresses()
{
    HMODULE mod = GetModuleHandleW(NULL);
    uintptr_t actualBase = (uintptr_t)mod;
    g_rebaseDelta = actualBase - kProfile.base;

    char b[200];
    _snprintf(b, sizeof(b), "module base=0x%016llX imagebase=0x%016llX delta=0x%016llX",
              (unsigned long long)actualBase, (unsigned long long)kProfile.base,
              (unsigned long long)g_rebaseDelta);
    WT_LOG_INFO(b);

    // ASLR 下基址必然不等于画像 imagebase —— 不能用基址相等做判据。
    // 真正可靠的判据是重定位后各关键 API 序言签名匹配。
    for (int i = 0; i < kAddrCount; ++i)
    {
        if (!kAddrs[i].sig) continue;
        const BYTE* q = (const BYTE*)Rebase(kAddrs[i].va);
        if (memcmp(q, kAddrs[i].sig, kAddrs[i].sigLen) != 0)
        {
            char eb[260];
            _snprintf(eb, sizeof(eb), "%s sig mismatch, got %s",
                      kAddrs[i].name, HexStr(q, kAddrs[i].sigLen).c_str());
            WT_LOG_ERROR(eb);
            return false;
        }
        char ob[80];
        _snprintf(ob, sizeof(ob), "%s signature verified after rebase", kAddrs[i].name);
        WT_LOG_INFO(ob);
    }
    return true;
}

static void ResolvePointers()
{
    p_gettop          = (fn_lua_gettop)VaOf("lua_gettop");
    p_settop          = (fn_lua_settop)VaOf("lua_settop");
    p_type            = (fn_lua_type)VaOf("lua_type");
    p_tolstring       = (fn_lua_tolstring)VaOf("lua_tolstring");
    p_tonumber        = (fn_lua_tonumber)VaOf("lua_tonumber");
    p_pushlstring     = (fn_lua_pushlstring)VaOf("lua_pushlstring");
    p_getfield        = (fn_lua_getfield)VaOf("lua_getfield");
    p_pushinteger     = (fn_lua_pushinteger)VaOf("lua_pushinteger");
    p_pushboolean     = (fn_lua_pushboolean)VaOf("lua_pushboolean");
    p_pushcclosure    = (fn_lua_pushcclosure)VaOf("lua_pushcclosure");
    p_luaL_register   = (fn_luaL_register)VaOf("luaL_register");
    p_Execute         = (fn_FrameScript_Execute)VaOf("FrameScript_Execute");
}

static void AutoConfigure()
{
    char path[MAX_PATH];
    if (!g_hSelfModule || !GetModuleFileNameA(g_hSelfModule, path, MAX_PATH)) return;
    char* slash = strrchr(path, '\\'); if (slash) *slash = 0;
    std::string cfgPath = std::string(path) + "\\WoWTranslateDirect.json";
    HANDLE h = CreateFileA(cfgPath.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h != INVALID_HANDLE_VALUE)
    {
        char buf[4096] = { 0 }; DWORD rd = 0;
        ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL); CloseHandle(h);
        if (rd > 0)
        {
            std::string raw(buf, rd);
            try { json disp = json::parse(raw); ApplyDisplayKeys(disp); }
            catch (...) { WT_LOG_WARN("display keys invalid, ignoring"); }

            // 与 x86 一致：把整份 JSON 交给 Translator，让它读 endpoint/apiKey/model。
            std::string r = wt::Translator::Inst().Configure(raw);
            WT_LOG_INFO("auto-config from file -> " + r);
            if (r.rfind("ok", 0) == 0) return;
        }
    }
    WT_LOG_INFO("no usable WoWTranslateDirect.json beside DLL, applying default");
    std::string r = wt::Translator::Inst().Configure(
        "{\"provider\":\"openai\",\"apiKey\":\"wtc\",\"model\":\"wtc\","
        "\"endpoint\":\"http://127.0.0.1:8080/v1/chat/completions\"}");
    WT_LOG_INFO("auto-config default console endpoint -> " + r);
}

static DWORD WINAPI InitThread(LPVOID)
{
    wt::wtSetSelfModule(g_hSelfModule);
    wt::LogInit();
    WT_LOG_INFO("WoWTranslateDirect 4.0.0-x64 v52 init (full driver injection) by ijnokmsc");
    WT_LOG_INFO(Fingerprint());
    AutoConfigure();
    Sleep(3000);

    if (!VerifyAddresses()) { WT_LOG_ERROR("init aborted: address verification failed"); return 1; }
    ResolvePointers();
    RebuildDriverChunk();

    if (!UnlockFnPtrValidator())
        WT_LOG_ERROR("fnptr validator unlock failed (C funcs may fatal on call)");
    g_hookTarget = (BYTE*)VaOf("lua_gettop");
    memcpy(g_origBytes, g_hookTarget, 14);
    WT_LOG_INFO("gettop original bytes: " + HexStr(g_origBytes, 14));
    if (!InstallHook()) { WT_LOG_ERROR("init aborted: hook install failed"); return 1; }
    WT_LOG_INFO("14B hook installed, waiting for global L");

    DWORD lastHooked = 2; LONG beat = 0;
    for (;;)
    {
        Sleep(30000);
        beat++;
        BYTE now[14]; memcpy(now, g_hookTarget, 14);
        bool hooked = memcmp(now, g_origBytes, 14) != 0;
        char hb[260];
        _snprintf(hb, sizeof(hb),
                  "heartbeat: bytes=%s calls=%d globalL=0x%016llX regDone=%d driverDone=%d attempts=%d",
                  hooked ? "hooked" : "ORIGINAL(removed)", (int)g_gettopCalls,
                  (unsigned long long)(uintptr_t)g_globalL,
                  (int)g_registerDone, (int)g_driverDone, (int)g_driverAttempts);
        if (hooked != (lastHooked == 1) || (beat % 10) == 0)
        {
            if (hooked) WT_LOG_INFO(hb);
            else WT_LOG_ERROR(hb);
            lastHooked = hooked ? 1 : 0;
        }
    }
}

// ==================== 自检导出 ====================

extern "C" __declspec(dllexport) const char* __cdecl WoWTranslateDirect_SelfTest(void)
{
    static std::string result;
    result.clear();
    static const char gbk[] = { (char)0xD3,(char)0xA2,(char)0xD0,(char)0xDB,
                                (char)0xC4,(char)0xA3,(char)0xCA,(char)0xBD,0 };
    std::string rt = wt::Utf8ToGbk(wt::GbkToUtf8(gbk));
    result += (rt == gbk) ? "gbk_roundtrip=OK" : "gbk_roundtrip=FAIL";
    std::string g = wt::Utf8ToGbk("\xE8\x8B\xB1\xE9\x9B\x84\xE6\xA8\xA1\xE5\xBC\x8F");
    result += (memcmp(g.data(), gbk, 8) == 0) ? " utf8_to_gbk=OK" : " utf8_to_gbk=FAIL";
    std::string esc = wt::JsonEscapeRaw(std::string("a\"b\\c\nd\x01"));
    result += (esc == "a\\\"b\\\\c\\nd\\u0001") ? " json_escape=OK" : " json_escape=FAIL";
    result += " arch=x64 driver=full";
    return result.c_str();
}

BOOL APIENTRY DllMain(HMODULE hModule, DWORD reason, LPVOID)
{
    switch (reason)
    {
        case DLL_PROCESS_ATTACH:
            g_hSelfModule = hModule;
            DisableThreadLibraryCalls(hModule);
            CreateThread(NULL, 0, InitThread, NULL, 0, NULL);
            break;
        case DLL_PROCESS_DETACH:
            wt::Translator::Inst().Shutdown();
            break;
        default: break;
    }
    return TRUE;
}

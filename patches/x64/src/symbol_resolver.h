#pragma once
// symbol_resolver.h — x64 客户端符号运行时解析（特征码扫描 + 锚点解析 + 外部覆盖）
//
// 目标：客户端 exe 每次更新（重编译）后无需重编 DLL：
//   1) 函数符号：内置带通配 mask 的特征码（相对位移/立即数自动通配），启动时在
//      主模块可执行节内扫描，要求全模块唯一命中；
//   2) 全局数据（锚点解析）：
//      · 全局 lua_State* 槽：扫描 FrameScript_Execute 函数体内的 RIP 相对 qword load
//        (REX.W 8B /r, mod=00 rm=101) 收集 .data 候选；首次 hook 到真实 L 后由
//        *(cand) == L 反证确认（OnGetTop 内完成）；
//      · 反篡改 C 函数指针校验器：在非可执行节内定位 "Invalid function pointer" 字符串
//        → 扫描 .text 中引用它的 LEA RIP 指令 → 在引用点前窗口内解析 qword load 对
//        (lo, hi=lo+8) 与 E8 调用目标（惰性初始化函数）；若区间未初始化则调用 init 并校验；
//   3) 外部覆盖：DLL 旁 WoWTranslateDirect.symbols.json 可按名称覆盖任意符号 RVA
//      （键：函数名 / global_l_ptr / fnptr_range_lo / fnptr_range_hi / fnptr_range_init，
//       值为 0x 十六进制字符串或整数）。

#include <map>
#include <string>

enum WtcSymId
{
    WTCSYM_lua_gettop = 0,
    WTCSYM_lua_settop,
    WTCSYM_lua_type,
    WTCSYM_lua_tolstring,
    WTCSYM_lua_tonumber,
    WTCSYM_lua_pushlstring,
    WTCSYM_lua_getfield,
    WTCSYM_luaL_register,
    WTCSYM_FrameScript_Execute,
    WTCSYM_COUNT
};
static const char* kWtcSymNames[WTCSYM_COUNT] = {
    "lua_gettop", "lua_settop", "lua_type", "lua_tolstring", "lua_tonumber",
    "lua_pushlstring", "lua_getfield", "luaL_register", "FrameScript_Execute"
};

// 特征码（pat 为字节，msk: 0xFF 必须相等 / 0x00 通配）
// 来源：2026-12-16 新客户端 exe 实测（每组均在 .text 内唯一命中）。

// lua_gettop: 21B
static const BYTE kPat_lua_gettop[21] = { 0x48,0x8B,0x51,0x18,0x48,0xB8,0xAB,0xAA,0xAA,0xAA,0xAA,0xAA,0xAA,0x2A,0x48,0x2B,0x51,0x20,0x48,0xF7,0xEA };
static const BYTE kMsk_lua_gettop[21] = { 0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF };

// lua_settop: 14B
static const BYTE kPat_lua_settop[14] = { 0x48,0x63,0xC2,0x4C,0x8B,0xC1,0x85,0xD2,0x78,0x5A,0x48,0x8B,0x51,0x20 };
static const BYTE kMsk_lua_settop[14] = { 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0x00 };

// lua_type: 21B
static const BYTE kPat_lua_type[21] = { 0x48,0x83,0xEC,0x28,0xE8,0x87,0xE0,0xFF,0xFF,0x48,0x8D,0x0D,0x88,0x05,0xD1,0x00,0x48,0x3B,0xC1,0x75,0x0A };
static const BYTE kMsk_lua_type[21] = { 0xFF,0xFF,0xFF,0x00,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0x00 };

// lua_tolstring: 37B
static const BYTE kPat_lua_tolstring[37] = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x20,0x49,0x8B,0xD8,0x8B,0xF2,0x48,0x8B,0xF9,0xE8,0xF4,0xE1,0xFF,0xFF,0x4C,0x8B,0xD8,0x83,0x78,0x08,0x04,0x74,0x50 };
static const BYTE kMsk_lua_tolstring[37] = { 0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0xFF,0x00 };

// lua_tonumber: 36B
static const BYTE kPat_lua_tonumber[36] = { 0x48,0x83,0xEC,0x48,0xE8,0x67,0xE1,0xFF,0xFF,0x83,0x78,0x08,0x03,0x74,0x1A,0x48,0x8D,0x54,0x24,0x20,0x48,0x8B,0xC8,0xE8,0xD4,0x16,0x01,0x00,0x48,0x85,0xC0,0x75,0x08,0x0F,0x57,0xC0 };
static const BYTE kMsk_lua_tonumber[36] = { 0xFF,0xFF,0xFF,0x00,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0x00,0x00,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF };

// lua_pushlstring: 16B
static const BYTE kPat_lua_pushlstring[16] = { 0x40,0x53,0x55,0x56,0x57,0x48,0x83,0xEC,0x28,0x4C,0x8B,0x49,0x28,0x49,0x8B,0xF0 };
static const BYTE kMsk_lua_pushlstring[16] = { 0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF };

// lua_getfield: 96B（较长：与邻近 lua_setfield 家族前 64B 几乎相同，需覆盖到压栈分支区分）
static const BYTE kPat_lua_getfield[96] = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x40,0x49,0x8B,0xD8,0x48,0x8B,0xF1,0xE8,0xE6,0xF5,0xFF,0xFF,0x48,0x8B,0x15,0x37,0x9A,0x3B,0x01,0x48,0x8B,0xCB,0x48,0x89,0x54,0x24,0x30,0x48,0x8B,0xF8,0xE8,0x31,0x58,0xC5,0x00,0x4C,0x8B,0xC0,0x48,0x8B,0xD3,0x48,0x8B,0xCE,0xE8,0xC1,0xCF,0x00,0x00,0x4C,0x8B,0x4E,0x18,0x4C,0x8D,0x44,0x24,0x20,0x48,0x8B,0xD7,0x48,0x89,0x44,0x24,0x20,0x48,0x8B,0xCE,0xC7,0x44,0x24,0x28,0x04,0x00,0x00,0x00,0xE8,0xF0,0x26,0x01,0x00 };
static const BYTE kMsk_lua_getfield[96] = { 0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0x00,0xFF,0x00,0x00,0x00,0x00 };

// luaL_register: 36B（8B thunk + int3 填充 + 下一函数序言）
static const BYTE kPat_luaL_register[36] = { 0x45,0x33,0xC9,0xE9,0x18,0xFC,0xFF,0xFF,0xCC,0xCC,0xCC,0xCC,0xCC,0xCC,0xCC,0xCC,0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x74,0x24,0x10,0x57,0x48,0x83,0xEC,0x20,0x49,0x8B,0xD8,0x8B,0xFA };
static const BYTE kMsk_luaL_register[36] = { 0xFF,0xFF,0xFF,0xFF,0x00,0x00,0x00,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0xFF };

// FrameScript_Execute: 25B
static const BYTE kPat_FrameScript_Execute[25] = { 0x48,0x89,0x5C,0x24,0x08,0x48,0x89,0x6C,0x24,0x10,0x56,0x57,0x41,0x56,0x48,0x83,0xEC,0x20,0x83,0x05,0xA7,0x12,0x3C,0x01,0x01 };
static const BYTE kMsk_FrameScript_Execute[25] = { 0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0xFF,0x00,0xFF,0xFF,0x00,0x00,0x00,0x00,0x00 };

struct WtcSymPattern { int id; const BYTE* pat; const BYTE* msk; int len; };
static const WtcSymPattern kWtcSymPatterns[] = {
    { WTCSYM_lua_gettop,           kPat_lua_gettop,           kMsk_lua_gettop,           sizeof(kPat_lua_gettop) },
    { WTCSYM_lua_settop,           kPat_lua_settop,           kMsk_lua_settop,           sizeof(kPat_lua_settop) },
    { WTCSYM_lua_type,             kPat_lua_type,             kMsk_lua_type,             sizeof(kPat_lua_type) },
    { WTCSYM_lua_tolstring,        kPat_lua_tolstring,        kMsk_lua_tolstring,        sizeof(kPat_lua_tolstring) },
    { WTCSYM_lua_tonumber,         kPat_lua_tonumber,         kMsk_lua_tonumber,         sizeof(kPat_lua_tonumber) },
    { WTCSYM_lua_pushlstring,      kPat_lua_pushlstring,      kMsk_lua_pushlstring,      sizeof(kPat_lua_pushlstring) },
    { WTCSYM_lua_getfield,         kPat_lua_getfield,         kMsk_lua_getfield,         sizeof(kPat_lua_getfield) },
    { WTCSYM_luaL_register,        kPat_luaL_register,        kMsk_luaL_register,        sizeof(kPat_luaL_register) },
    { WTCSYM_FrameScript_Execute,  kPat_FrameScript_Execute,  kMsk_FrameScript_Execute,  sizeof(kPat_FrameScript_Execute) },
};

struct WtcPeSection { DWORD va, vsize, chars; };

static uintptr_t g_imageBase = 0;
static uintptr_t g_imageSize = 0;
static uintptr_t g_rebaseDelta = 0;                 // 兼容日志：实际 base - 0x140000000
static uintptr_t g_sym[WTCSYM_COUNT] = { 0 };
static WtcPeSection g_sections[24];
static int  g_sectionCount = 0;
static DWORD g_textVa = 0, g_textSize = 0;

// 全局 lua_State* 槽（地址）与候选列表；确认由 OnGetTop 在首次收到真实 L 时完成
static uintptr_t g_globalLPtr = 0;
static uintptr_t g_globalLCands[16];
static int  g_globalLCandCount = 0;
static bool g_globalLFallbackLogged = false;

// 反篡改校验器（数据区间 + 惰性初始化函数）
static uintptr_t g_fnptrLo = 0, g_fnptrHi = 0, g_fnptrInit = 0;

static std::map<std::string, uintptr_t> g_symOverrides;

static uintptr_t WtcSymAddr(int id) { return g_sym[id]; }

// ==================== PE 布局 ====================

static bool WtcParseMainPe()
{
    uintptr_t base = (uintptr_t)GetModuleHandleW(NULL);
    if (!base) return false;
    IMAGE_DOS_HEADER* dos = (IMAGE_DOS_HEADER*)base;
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    IMAGE_NT_HEADERS64* nt = (IMAGE_NT_HEADERS64*)(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    g_imageBase = base;
    g_imageSize = nt->OptionalHeader.SizeOfImage;
    g_rebaseDelta = base - 0x140000000ULL;
    IMAGE_SECTION_HEADER* sh = IMAGE_FIRST_SECTION(nt);
    g_sectionCount = 0;
    g_textVa = 0; g_textSize = 0;
    for (int i = 0; i < nt->FileHeader.NumberOfSections && g_sectionCount < 24; ++i, ++sh)
    {
        WtcPeSection& s = g_sections[g_sectionCount++];
        s.va = sh->VirtualAddress;
        s.vsize = sh->Misc.VirtualSize;
        s.chars = sh->Characteristics;
        if ((s.chars & IMAGE_SCN_MEM_EXECUTE) && s.vsize > g_textSize)
        { g_textVa = s.va; g_textSize = s.vsize; }
    }
    return g_textSize != 0;
}

static bool WtcRvaInData(uintptr_t rva)
{
    for (int i = 0; i < g_sectionCount; ++i)
    {
        const WtcPeSection& s = g_sections[i];
        if (s.chars & IMAGE_SCN_MEM_EXECUTE) continue;
        if (rva >= s.va && rva < (uintptr_t)s.va + s.vsize) return true;
    }
    return false;
}

// ==================== 特征码扫描 ====================

static int WtcScanPatternText(const BYTE* pat, const BYTE* msk, int len, DWORD* outRvas, int maxOut)
{
    if (!g_textSize || !g_textVa || len <= 0) return 0;
    const BYTE* p = (const BYTE*)(g_imageBase + g_textVa);
    DWORD n = g_textSize;
    int found = 0;
    if ((DWORD)len > n) return 0;
    DWORD i = 0;
    while (i + (DWORD)len <= n)
    {
        // 所有内置模式首字节 mask 均为 FF，用 memchr 定位候选起点
        const void* hit = memchr(p + i, pat[0], (size_t)(n - (DWORD)len - i + 1));
        if (!hit) break;
        DWORD off = (DWORD)((const BYTE*)hit - p);
        bool ok = true;
        for (int j = 1; j < len; ++j)
            if (msk[j] == 0xFF && p[off + j] != pat[j]) { ok = false; break; }
        if (ok)
        {
            if (found < maxOut) outRvas[found] = g_textVa + off;
            ++found;
            if (found >= maxOut) break;   // 调用方只区分 0 / 1 / >1
        }
        i = off + 1;
    }
    return found;
}

// ==================== 外部覆盖文件 ====================

static bool WtcOverrideU64(const char* key, uintptr_t* out)
{
    auto it = g_symOverrides.find(key);
    if (it == g_symOverrides.end()) return false;
    *out = it->second;
    return true;
}

static void WtcLoadOverrides()
{
    g_symOverrides.clear();
    char path[MAX_PATH];
    HMODULE hSelf = NULL;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                            GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            (LPCWSTR)&WtcLoadOverrides, &hSelf)) return;
    if (!GetModuleFileNameA(hSelf, path, MAX_PATH)) return;
    char* slash = strrchr(path, '\\'); if (slash) *slash = 0;
    std::string fp = std::string(path) + "\\WoWTranslateDirect.symbols.json";
    HANDLE h = CreateFileA(fp.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return;
    char buf[8192] = { 0 }; DWORD rd = 0;
    ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL); CloseHandle(h);
    if (!rd) return;
    try
    {
        json j = json::parse(std::string(buf, rd));
        if (!j.is_object()) return;
        for (auto it = j.begin(); it != j.end(); ++it)
        {
            unsigned long long v = 0;
            if (it.value().is_string())
            {
                std::string s = it.value().get<std::string>();
                v = strtoull(s.c_str(), NULL, 0);
            }
            else if (it.value().is_number_unsigned()) v = it.value().get<unsigned long long>();
            else if (it.value().is_number_integer()) v = (unsigned long long)it.value().get<long long>();
            else continue;
            g_symOverrides[it.key()] = (uintptr_t)v;
        }
        char b[200];
        _snprintf(b, sizeof(b), "symbol overrides loaded: %d entries (%s)",
                  (int)g_symOverrides.size(), fp.c_str());
        WT_LOG_INFO(b);
    }
    catch (...) { WT_LOG_WARN("symbol overrides invalid json, ignored"); }
}

// ==================== 符号解析主流程 ====================

static bool WtcResolveSymbols()
{
    if (!WtcParseMainPe()) { WT_LOG_ERROR("resolver: main PE parse failed"); return false; }
    DWORD t0 = GetTickCount();
    char b[320];
    _snprintf(b, sizeof(b), "resolver: image base=0x%016llX size=0x%llX text=[0x%X,+0x%X) sections=%d",
              (unsigned long long)g_imageBase, (unsigned long long)g_imageSize,
              g_textVa, g_textSize, g_sectionCount);
    WT_LOG_INFO(b);

    WtcLoadOverrides();

    bool allOk = true;
    int nOverride = 0, nPattern = 0;
    for (int id = 0; id < WTCSYM_COUNT; ++id)
    {
        const char* name = kWtcSymNames[id];
        uintptr_t rva = 0;
        if (WtcOverrideU64(name, &rva))
        {
            g_sym[id] = g_imageBase + rva;
            ++nOverride;
            _snprintf(b, sizeof(b), "sym %-18s = 0x%016llX (override rva=0x%llX)", name,
                      (unsigned long long)g_sym[id], (unsigned long long)rva);
            WT_LOG_INFO(b);
            continue;
        }
        const WtcSymPattern* sp = NULL;
        for (int k = 0; k < (int)(sizeof(kWtcSymPatterns) / sizeof(kWtcSymPatterns[0])); ++k)
            if (kWtcSymPatterns[k].id == id) { sp = &kWtcSymPatterns[k]; break; }
        if (!sp) { WT_LOG_ERROR(std::string("sym ") + name + ": no pattern defined"); allOk = false; continue; }
        DWORD hits[8]; memset(hits, 0, sizeof(hits));
        int n = WtcScanPatternText(sp->pat, sp->msk, sp->len, hits, 8);
        if (n == 1)
        {
            g_sym[id] = g_imageBase + hits[0];
            ++nPattern;
            _snprintf(b, sizeof(b), "sym %-18s = 0x%016llX (pattern %dB rva=0x%X)", name,
                      (unsigned long long)g_sym[id], sp->len, hits[0]);
            WT_LOG_INFO(b);
        }
        else
        {
            allOk = false;
            std::string extra;
            if (n > 1)
                for (int i = 0; i < n; ++i)
                { char hx[24]; _snprintf(hx, sizeof(hx), " 0x%X", hits[i]); extra += hx; }
            WT_LOG_ERROR(std::string("sym ") + name + (n == 0 ? ": pattern not found" : ": pattern ambiguous:") + extra);
        }
    }
    DWORD dt = GetTickCount() - t0;
    _snprintf(b, sizeof(b), "resolver: %d by pattern, %d by override, %d ms, %s",
              nPattern, nOverride, (int)dt, allOk ? "ALL OK" : "FAILED");
    if (allOk) WT_LOG_INFO(b); else WT_LOG_ERROR(b);
    return allOk;
}

// ==================== 锚点：全局 lua_State* 槽 ====================

static void WtcCollectGlobalLCandidates()
{
    g_globalLPtr = 0;
    g_globalLCandCount = 0;
    uintptr_t rva = 0;
    if (WtcOverrideU64("global_l_ptr", &rva))
    {
        g_globalLPtr = g_imageBase + rva;
        char b[180];
        _snprintf(b, sizeof(b), "global L slot = 0x%016llX (override rva=0x%llX)",
                  (unsigned long long)g_globalLPtr, (unsigned long long)rva);
        WT_LOG_INFO(b);
        return;
    }
    if (!g_sym[WTCSYM_FrameScript_Execute]) return;
    const BYTE* fn = (const BYTE*)g_sym[WTCSYM_FrameScript_Execute];
    DWORD fnRva = (DWORD)(g_sym[WTCSYM_FrameScript_Execute] - g_imageBase);
    const DWORD span = 0x100;
    for (DWORD off = 0; off + 7 <= span; ++off)
    {
        BYTE rex = fn[off];
        if ((rex & 0xF8) != 0x48) continue;       // REX.W
        if (fn[off + 1] != 0x8B) continue;        // mov r64, r/m64
        BYTE modrm = fn[off + 2];
        if ((modrm & 0xC7) != 0x05) continue;     // [rip+disp32]
        int32_t disp = *(const int32_t*)(fn + off + 3);
        uintptr_t trva = (uintptr_t)(fnRva + off + 7) + (intptr_t)disp;
        if (trva >= g_imageSize || (trva & 7) || !WtcRvaInData(trva)) continue;
        uintptr_t addr = g_imageBase + trva;
        bool dup = false;
        for (int i = 0; i < g_globalLCandCount; ++i) if (g_globalLCands[i] == addr) { dup = true; break; }
        if (!dup && g_globalLCandCount < 16) g_globalLCands[g_globalLCandCount++] = addr;
    }
    std::string s = "global L candidates (";
    char nb[16]; _snprintf(nb, sizeof(nb), "%d", g_globalLCandCount); s += nb; s += "):";
    for (int i = 0; i < g_globalLCandCount; ++i)
    {
        char hx[32]; _snprintf(hx, sizeof(hx), " 0x%016llX", (unsigned long long)g_globalLCands[i]);
        s += hx;
    }
    WT_LOG_INFO(s);
}

// ==================== 锚点：反篡改 C 函数指针校验器 ====================

typedef void (*fn_wtc_void_none)(void);

// 内层：纯 POD + SEH（C2712：SEH 函数内禁带析构对象）
static bool WtcCallNoArgSafe(uintptr_t fn)
{
    __try { ((fn_wtc_void_none)fn)(); return true; }
    __except (EXCEPTION_EXECUTE_HANDLER) { return false; }
}

static bool WtcLooksLikeFuncStart(const BYTE* q)
{
    switch (q[0])
    {
    case 0x40: case 0x41: case 0x44: case 0x48: case 0x4C:
    case 0x53: case 0x55: case 0x56: case 0x57: case 0xE9:
        return true;
    default: return false;
    }
}

static bool WtcResolveFnptrValidator()
{
    g_fnptrLo = g_fnptrHi = g_fnptrInit = 0;
    uintptr_t oLo = 0, oHi = 0, oInit = 0;
    if (WtcOverrideU64("fnptr_range_lo", &oLo) && WtcOverrideU64("fnptr_range_hi", &oHi))
    {
        g_fnptrLo = g_imageBase + oLo;
        g_fnptrHi = g_imageBase + oHi;
        if (WtcOverrideU64("fnptr_range_init", &oInit)) g_fnptrInit = g_imageBase + oInit;
        char b[220];
        _snprintf(b, sizeof(b), "fnptr validator override: lo=0x%016llX hi=0x%016llX init=0x%016llX",
                  (unsigned long long)g_fnptrLo, (unsigned long long)g_fnptrHi,
                  (unsigned long long)g_fnptrInit);
        WT_LOG_INFO(b);
        return true;
    }

    // 1) 在非可执行节内定位锚点字符串
    static const char kNeedle[] = "Invalid function pointer";
    const size_t nl = sizeof(kNeedle) - 1;
    uintptr_t strAddr = 0;
    for (int si = 0; si < g_sectionCount && !strAddr; ++si)
    {
        const WtcPeSection& sec = g_sections[si];
        if (sec.chars & IMAGE_SCN_MEM_EXECUTE) continue;
        const BYTE* p = (const BYTE*)(g_imageBase + sec.va);
        size_t n = sec.vsize;
        if (n < nl) continue;
        for (size_t i = 0; i + nl <= n; )
        {
            const void* h = memchr(p + i, kNeedle[0], n - nl - i + 1);
            if (!h) break;
            size_t off = (size_t)((const BYTE*)h - p);
            if (memcmp(p + off, kNeedle, nl) == 0) { strAddr = g_imageBase + sec.va + off; break; }
            i = off + 1;
        }
    }
    if (!strAddr) { WT_LOG_ERROR("fnptr validator: anchor string not found"); return false; }
    char b[260];
    _snprintf(b, sizeof(b), "fnptr validator: anchor string at 0x%016llX", (unsigned long long)strAddr);
    WT_LOG_INFO(b);

    // 2) .text 内扫描 RIP 相对 LEA（REX? 8D modrm(rm=101) disp32），目标 == 字符串
    const BYTE* t = (const BYTE*)(g_imageBase + g_textVa);
    DWORD siteCount = 0;
    DWORD sites[8];
    for (DWORD off = 0; off + 7 <= g_textSize && siteCount < 8; )
    {
        DWORD rexLen = 0, insLen = 0;
        if ((t[off] & 0xF0) == 0x40 && t[off + 1] == 0x8D) { rexLen = 1; insLen = 7; }
        else if (t[off] == 0x8D) { rexLen = 0; insLen = 6; }
        else { ++off; continue; }
        if (off + insLen > g_textSize) break;
        BYTE modrm = t[off + rexLen + 1];
        if ((modrm & 0xC7) != 0x05) { ++off; continue; }
        int32_t disp = *(const int32_t*)(t + off + rexLen + 2);
        uintptr_t trva = (uintptr_t)(g_textVa + off + insLen) + (intptr_t)disp;
        if (g_imageBase + trva == strAddr) sites[siteCount++] = g_textVa + off;
        ++off;
    }
    if (!siteCount) { WT_LOG_ERROR("fnptr validator: no xref to anchor string"); return false; }

    // 3) 每个引用点：前窗口找 qword load 全局对 (lo, lo+8) 与 E8 调用候选（惰性 init）
    for (DWORD s = 0; s < siteCount; ++s)
    {
        DWORD site = sites[s];
        DWORD win = (site > g_textVa + 0xA0) ? site - 0xA0 : g_textVa;

        uintptr_t tgtRvas[32]; int nT = 0;
        for (DWORD off = win - g_textVa; off + 7 <= site - g_textVa; ++off)
        {
            const BYTE* q = t + off;
            if ((q[0] & 0xF8) != 0x48 || q[1] != 0x8B) continue;
            if ((q[2] & 0xC7) != 0x05) continue;
            int32_t disp = *(const int32_t*)(q + 3);
            uintptr_t trva = (uintptr_t)(g_textVa + off + 7) + (intptr_t)disp;
            if (trva >= g_imageSize || (trva & 7) || !WtcRvaInData(trva)) continue;
            bool dup = false;
            for (int i = 0; i < nT; ++i) if (tgtRvas[i] == trva) { dup = true; break; }
            if (!dup && nT < 32) tgtRvas[nT++] = trva;
        }
        uintptr_t loRva = 0, hiRva = 0;
        for (int a = 0; a < nT && !loRva; ++a)
            for (int bb = 0; bb < nT; ++bb)
                if (tgtRvas[bb] == tgtRvas[a] + 8) { loRva = tgtRvas[a]; hiRva = tgtRvas[bb]; break; }
        if (!loRva) continue;

        uintptr_t initCands[8]; int nC = 0;
        for (DWORD off = win - g_textVa; off + 5 <= site - g_textVa; ++off)
        {
            const BYTE* q = t + off;
            if (q[0] != 0xE8) continue;
            int32_t rel = *(const int32_t*)(q + 1);
            uintptr_t trva = (uintptr_t)(g_textVa + off + 5) + (intptr_t)rel;
            if (trva < g_textVa || trva >= g_textVa + g_textSize) continue;
            const BYTE* ft = t + (trva - g_textVa);
            if (!WtcLooksLikeFuncStart(ft)) continue;
            uintptr_t fa = g_imageBase + trva;
            bool dup = false;
            for (int i = 0; i < nC; ++i) if (initCands[i] == fa) { dup = true; break; }
            if (!dup && nC < 8) initCands[nC++] = fa;
        }

        volatile DWORD64* pLo = (volatile DWORD64*)(g_imageBase + loRva);
        volatile DWORD64* pHi = (volatile DWORD64*)(g_imageBase + hiRva);
        bool ok = (*pLo && *pHi && *pHi > *pLo &&
                   *pLo >= g_imageBase && *pHi <= g_imageBase + g_imageSize);
        uintptr_t chosenInit = 0;
        if (!ok)
        {
            for (int c = 0; c < nC; ++c)
            {
                WtcCallNoArgSafe(initCands[c]);
                if (*pLo && *pHi && *pHi > *pLo &&
                    *pLo >= g_imageBase && *pHi <= g_imageBase + g_imageSize)
                { chosenInit = initCands[c]; ok = true; break; }
            }
        }
        if (!ok) continue;

        g_fnptrLo = g_imageBase + loRva;
        g_fnptrHi = g_imageBase + hiRva;
        g_fnptrInit = chosenInit;
        _snprintf(b, sizeof(b),
                  "fnptr validator: xref@0x%X lo=0x%016llX hi=0x%016llX init=0x%016llX (anchor)",
                  site, (unsigned long long)g_fnptrLo, (unsigned long long)g_fnptrHi,
                  (unsigned long long)g_fnptrInit);
        WT_LOG_INFO(b);
        return true;
    }
    WT_LOG_ERROR("fnptr validator: no valid window around string xref");
    return false;
}

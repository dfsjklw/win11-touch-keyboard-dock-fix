// ==WindhawkMod==
// @id              force-docked-touch-keyboard
// @name            Force Docked Touch Keyboard (Fix 18" & RDP Limit)
// @description     Restores Windows 11 touch keyboard Docked mode on >=18" monitors and RDP sessions by patching only the three >18.0" checks in TextInput.dll.
// @version         2.0.0
// @author          dfsjklw
// @github          https://github.com/dfsjklw/win11-touch-keyboard-dock-fix
// @include         TextInputHost.exe
// @architecture    x86-64
// ==/WindhawkMod==

// ==WindhawkModReadme==
/*
# Force Docked Touch Keyboard (Fix 18" & RDP Limit)

Windows 11 disables **Docked mode** for the virtual touch keyboard whenever a
display reports a physical diagonal size **>= 18 inches** — forcing it into
floating-only mode and hiding the dock button.

This also breaks **Remote Desktop (RDP)** sessions (even on small tablets or
phones), because the RDP virtual display driver reports a hardcoded physical
size of **`1000mm x 1000mm` (~55.68"–56.20")** with no EDID to override.

## How it works

Instead of spoofing `GetMonitorDiagonalInches` globally (which can distort
keyboard height/scaling buckets), this mod leaves the diagonal getter intact
and patches only the three `seta` instructions immediately following the
`ucomisd 0.0 -> fallback 12.0 -> comisd 18.0` checks inside `TextInput.dll`:

- `KeyboardLayoutPositionEnabled_wide_floating` check (`seta bl` -> `xor bl, bl; nop`)
- `KeyboardLayoutPositionEnabled_full_floating` check (`seta [rbp-0x48]` -> `mov byte ptr [rbp-0x48], 0`)
- Controller / `wide_floating` check (`seta bl` -> `xor bl, bl; nop`)

All patches are matched by instruction pattern **and** verified against the
actual referenced IEEE-754 `double` constants (`0.0`, `12.0`, `18.0`).
Patches are cleanly reverted when the mod is unloaded.

No EDID edits, registry hive edits, or system file modifications on disk.

Tested on **Windows 11 Pro 25H2 (Build 26200.8655)**.
*/
// ==/WindhawkModReadme==

// ==WindhawkModSettings==
/*
- OnlyInRemoteSession: true
  $name: Only apply in RDP sessions
  $description: When enabled, patches are applied only if SM_REMOTESESSION is non-zero.
- LogDiagonalChanges: true
  $name: Log monitor diagonal changes
  $description: Pass-through observer hook on GetMonitorDiagonalInches that logs only when the reported diagonal value changes (never modifies the value).
*/
// ==/WindhawkModSettings==

#include <windows.h>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

struct {
    bool onlyInRemoteSession;
    bool logDiagonalChanges;
} g_settings;

struct PatchSite {
    BYTE* addr;
    BYTE origBytes[4];
    BYTE patchBytes[4];
    size_t len;
    bool applied;
};

static std::vector<PatchSite> g_patches;
static bool g_patched = false;
static bool g_observerHooked = false;

static std::atomic<double> g_lastLoggedDiagonal{-1.0};

using GetMonitorDiagonalInches_t = double(__fastcall*)(void* pThis);
static GetMonitorDiagonalInches_t g_origGetMonitorDiagonalInches = nullptr;

double __fastcall Hook_ObserveMonitorDiagonalInches(void* pThis) {
    double orig = g_origGetMonitorDiagonalInches(pThis);
    if (g_settings.logDiagonalChanges) {
        double prev = g_lastLoggedDiagonal.load(std::memory_order_relaxed);
        if (prev < 0.0 || std::fabs(orig - prev) > 0.001) {
            if (g_lastLoggedDiagonal.compare_exchange_strong(prev, orig, std::memory_order_relaxed)) {
                Wh_Log(L"MonitorDiagonalInches changed: %.2f -> %.2f (pass-through, unmodified)", prev, orig);
            }
        }
    }
    return orig;
}

static bool ReadDoubleSafe(BYTE* imgBase, DWORD imgSize, intptr_t rva, double* out) {
    if (rva < 0 || static_cast<size_t>(rva) + sizeof(double) > imgSize) {
        return false;
    }
    std::memcpy(out, imgBase + rva, sizeof(double));
    return true;
}

static bool ApplyPatch(PatchSite& site) {
    if (site.applied) {
        return true;
    }
    DWORD oldProt = 0;
    if (!VirtualProtect(site.addr, site.len, PAGE_EXECUTE_READWRITE, &oldProt)) {
        Wh_Log(L"VirtualProtect failed at %p (err=%lu)", site.addr, GetLastError());
        return false;
    }
    std::memcpy(site.addr, site.patchBytes, site.len);
    FlushInstructionCache(GetCurrentProcess(), site.addr, site.len);
    VirtualProtect(site.addr, site.len, oldProt, &oldProt);
    site.applied = true;
    return true;
}

static void RevertAllPatches() {
    for (auto& site : g_patches) {
        if (!site.applied) {
            continue;
        }
        DWORD oldProt = 0;
        if (VirtualProtect(site.addr, site.len, PAGE_EXECUTE_READWRITE, &oldProt)) {
            std::memcpy(site.addr, site.origBytes, site.len);
            FlushInstructionCache(GetCurrentProcess(), site.addr, site.len);
            VirtualProtect(site.addr, site.len, oldProt, &oldProt);
            site.applied = false;
            Wh_Log(L"Reverted patch at %p", site.addr);
        }
    }
    g_patches.clear();
    g_patched = false;
}

static bool PatchThreeChecks(HMODULE hMod) {
    if (g_patched || !hMod) {
        return g_patched;
    }

    auto dos = reinterpret_cast<PIMAGE_DOS_HEADER>(hMod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    auto nt = reinterpret_cast<PIMAGE_NT_HEADERS64>(
        reinterpret_cast<BYTE*>(hMod) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }

    BYTE* base = reinterpret_cast<BYTE*>(hMod);
    DWORD imgSize = nt->OptionalHeader.SizeOfImage;

    std::vector<PatchSite> found;
    auto sec = IMAGE_FIRST_SECTION(nt);
    for (WORD s = 0; s < nt->FileHeader.NumberOfSections; s++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
            continue;
        }
        BYTE* start = base + sec->VirtualAddress;
        DWORD size = sec->Misc.VirtualSize;
        if (size < 32) {
            continue;
        }

        // Pattern:
        //   +00: 66 0F 2E 35 disp32   ucomisd xmm6, [0.0]
        //   +08: 7A 0A                jp      +0x0a
        //   +10: 75 08                jne     +0x08
        //   +12: F2 0F 10 35 disp32   movsd   xmm6, [12.0]
        //   +20: 66 0F 2F 35 disp32   comisd  xmm6, [18.0]
        //   +28: 0F 97 ...            seta    reg8 / [rbp+disp8]
        for (DWORD off = 0; off + 32 <= size; off++) {
            BYTE* p = start + off;
            if (p[0] != 0x66 || p[1] != 0x0F || p[2] != 0x2E || p[3] != 0x35) {
                continue;
            }
            if (p[8] != 0x7A || p[9] != 0x0A || p[10] != 0x75 || p[11] != 0x08) {
                continue;
            }
            if (p[12] != 0xF2 || p[13] != 0x0F || p[14] != 0x10 || p[15] != 0x35) {
                continue;
            }
            if (p[20] != 0x66 || p[21] != 0x0F || p[22] != 0x2F || p[23] != 0x35) {
                continue;
            }
            if (p[28] != 0x0F || p[29] != 0x97) {
                continue;
            }

            int32_t d0Off = 0, d12Off = 0, d18Off = 0;
            std::memcpy(&d0Off, p + 4, 4);
            std::memcpy(&d12Off, p + 16, 4);
            std::memcpy(&d18Off, p + 24, 4);

            intptr_t rvaBase = static_cast<intptr_t>(sec->VirtualAddress + off);
            double d0 = -1.0, d12 = -1.0, d18 = -1.0;
            if (!ReadDoubleSafe(base, imgSize, rvaBase + 8 + d0Off, &d0) ||
                !ReadDoubleSafe(base, imgSize, rvaBase + 20 + d12Off, &d12) ||
                !ReadDoubleSafe(base, imgSize, rvaBase + 28 + d18Off, &d18)) {
                continue;
            }
            if (d0 != 0.0 || d12 != 12.0 || d18 != 18.0) {
                continue;
            }

            BYTE modrm = p[30];
            PatchSite site{};
            site.addr = p + 28;
            site.applied = false;

            if (modrm == 0xC3) {
                // seta bl (0F 97 C3) -> xor bl, bl; nop (30 DB 90)
                site.len = 3;
                std::memcpy(site.origBytes, site.addr, 3);
                site.patchBytes[0] = 0x30;
                site.patchBytes[1] = 0xDB;
                site.patchBytes[2] = 0x90;
                found.push_back(site);
            } else if ((modrm & 0xF8) == 0xC0) {
                // seta r8_low (0F 97 C0..C7) -> xor r8_low, r8_low; nop
                BYTE reg = modrm & 0x07;
                site.len = 3;
                std::memcpy(site.origBytes, site.addr, 3);
                site.patchBytes[0] = 0x30;
                site.patchBytes[1] = static_cast<BYTE>(0xC0 | (reg << 3) | reg);
                site.patchBytes[2] = 0x90;
                found.push_back(site);
            } else if (modrm == 0x45) {
                // seta byte ptr [rbp+disp8] (0F 97 45 xx) -> mov byte ptr [rbp+disp8], 0 (C6 45 xx 00)
                BYTE disp8 = p[31];
                site.len = 4;
                std::memcpy(site.origBytes, site.addr, 4);
                site.patchBytes[0] = 0xC6;
                site.patchBytes[1] = 0x45;
                site.patchBytes[2] = disp8;
                site.patchBytes[3] = 0x00;
                found.push_back(site);
            } else {
                Wh_Log(L"Matched >18.0 check at offset 0x%llx, unsupported ModRM 0x%02X",
                       static_cast<unsigned long long>(rvaBase + 28), modrm);
            }
        }
    }

    if (found.empty()) {
        Wh_Log(L"No >18.0 dock/float check sites matched in TextInput.dll at %p", hMod);
        return false;
    }

    Wh_Log(L"Found %zu >18.0 dock/float check site(s) in TextInput.dll at %p", found.size(), hMod);
    g_patches = std::move(found);
    size_t appliedCount = 0;
    for (auto& site : g_patches) {
        if (ApplyPatch(site)) {
            appliedCount++;
            Wh_Log(L"Patched offset 0x%llx (%02X %02X %02X%s -> %02X %02X %02X%s)",
                   static_cast<unsigned long long>(site.addr - base),
                   site.origBytes[0], site.origBytes[1], site.origBytes[2],
                   site.len == 4 ? L" .." : L"",
                   site.patchBytes[0], site.patchBytes[1], site.patchBytes[2],
                   site.len == 4 ? L" 00" : L"");
        }
    }

    g_patched = (appliedCount > 0);
    return g_patched;
}

static void* FindGetMonitorDiagonalInches(HMODULE hMod) {
    if (!hMod) {
        return nullptr;
    }
    auto dos = reinterpret_cast<PIMAGE_DOS_HEADER>(hMod);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return nullptr;
    }
    auto nt = reinterpret_cast<PIMAGE_NT_HEADERS64>(
        reinterpret_cast<BYTE*>(hMod) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return nullptr;
    }

    auto sec = IMAGE_FIRST_SECTION(nt);
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; i++, sec++) {
        if (!(sec->Characteristics & IMAGE_SCN_MEM_EXECUTE)) {
            continue;
        }
        BYTE* start = reinterpret_cast<BYTE*>(hMod) + sec->VirtualAddress;
        DWORD size = sec->Misc.VirtualSize;
        if (size < 0x30) {
            continue;
        }
        for (DWORD off = 0x13; off + 22 <= size; off++) {
            BYTE* p = start + off;
            if (p[0] == 0x48 && p[1] == 0x8B && p[2] == 0x01 &&
                p[3] == 0x48 && p[4] == 0x8D && p[5] == 0x15 &&
                p[10] == 0x48 && p[11] == 0x8B && p[12] == 0x40 && p[13] == 0x78 &&
                p[14] == 0x48 && p[15] == 0x3B && p[16] == 0xC2 &&
                p[17] == 0x48 && p[18] == 0x8D && p[19] == 0x54 && p[20] == 0x24 && p[21] == 0x20) {
                BYTE* fn = p - 0x13;
                if (fn[0] == 0x48 && fn[1] == 0x83 && fn[2] == 0xEC && fn[3] == 0x38) {
                    return fn;
                }
            }
        }
    }
    return nullptr;
}

static void TryProcessTextInput(HMODULE hMod, bool applyHookNow) {
    if (!hMod) {
        return;
    }

    if (g_settings.onlyInRemoteSession && GetSystemMetrics(SM_REMOTESESSION) == 0) {
        Wh_Log(L"Not in RDP session and OnlyInRemoteSession is enabled; skipping patch");
        return;
    }

    PatchThreeChecks(hMod);

    if (g_settings.logDiagonalChanges && !g_observerHooked) {
        void* fn = FindGetMonitorDiagonalInches(hMod);
        if (fn && Wh_SetFunctionHook(fn,
                                     reinterpret_cast<void*>(Hook_ObserveMonitorDiagonalInches),
                                     reinterpret_cast<void**>(&g_origGetMonitorDiagonalInches))) {
            g_observerHooked = true;
            if (applyHookNow) {
                Wh_ApplyHookOperations();
            }
            Wh_Log(L"Pass-through diagonal observer attached at offset 0x%llx",
                   static_cast<unsigned long long>(
                       reinterpret_cast<BYTE*>(fn) - reinterpret_cast<BYTE*>(hMod)));
        }
    }
}

using LoadLibraryExW_t = decltype(&LoadLibraryExW);
static LoadLibraryExW_t g_origLoadLibraryExW = nullptr;

HMODULE WINAPI Hook_LoadLibraryExW(LPCWSTR lpLibFileName, HANDLE hFile, DWORD dwFlags) {
    HMODULE hMod = g_origLoadLibraryExW(lpLibFileName, hFile, dwFlags);
    if (hMod && !g_patched && lpLibFileName) {
        const wchar_t* name = lpLibFileName;
        for (const wchar_t* p = lpLibFileName; *p; p++) {
            if (*p == L'\\' || *p == L'/') {
                name = p + 1;
            }
        }
        if (_wcsicmp(name, L"TextInput.dll") == 0) {
            TryProcessTextInput(hMod, true);
        }
    }
    return hMod;
}

static void LoadSettings() {
    g_settings.onlyInRemoteSession = Wh_GetIntSetting(L"OnlyInRemoteSession") != 0;
    g_settings.logDiagonalChanges = Wh_GetIntSetting(L"LogDiagonalChanges") != 0;
}

BOOL Wh_ModInit() {
    Wh_Log(L"Init force-docked-touch-keyboard");
    LoadSettings();

    HMODULE hTextInput = GetModuleHandleW(L"TextInput.dll");
    if (hTextInput) {
        TryProcessTextInput(hTextInput, false);
    } else {
        Wh_Log(L"TextInput.dll not loaded yet; hooking LoadLibraryExW");
        HMODULE hKernelBase = GetModuleHandleW(L"kernelbase.dll");
        if (hKernelBase) {
            void* pLoadLib = reinterpret_cast<void*>(GetProcAddress(hKernelBase, "LoadLibraryExW"));
            if (pLoadLib) {
                Wh_SetFunctionHook(pLoadLib,
                                   reinterpret_cast<void*>(Hook_LoadLibraryExW),
                                   reinterpret_cast<void**>(&g_origLoadLibraryExW));
            }
        }
    }
    return TRUE;
}

void Wh_ModSettingsChanged() {
    LoadSettings();
}

void Wh_ModUninit() {
    RevertAllPatches();
    Wh_Log(L"Uninit force-docked-touch-keyboard");
}

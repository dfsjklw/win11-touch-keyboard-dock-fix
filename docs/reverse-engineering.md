# Reverse Engineering Notes: Windows 11 Touch Keyboard 18" Docked Mode Limit

Target inspected (read-only) on **Windows 11 Pro 25H2 (`Build 26200.8655`)**:
- `C:\Windows\SystemApps\MicrosoftWindows.Client.CBS_cw5n1h2txyewy\TextInputHost.exe`
- `C:\Windows\SystemApps\MicrosoftWindows.Client.CBS_cw5n1h2txyewy\TextInput.dll`
- `C:\Windows\SystemApps\MicrosoftWindows.Client.CBS_cw5n1h2txyewy\InputApp.dll`

No Windows binaries are distributed in this repository.

---

## 1. The Three `> 18.0` Checks in `TextInput.dll`

The constant `double 18.0` (RVA `0x7ad578` on Build `26200.8655`) is compared against the monitor diagonal returned by `GetMonitorDiagonalInches` (RVA `0x38e78`) in three identical inline sequences:

| RVA of `seta` | Nearby Preference String | Original Instruction | Patched Instruction |
| :--- | :--- | :--- | :--- |
| `0x57e93` | `KeyboardLayoutPositionEnabled_wide_floating` | `0F 97 C3` (`seta bl`) | `30 DB 90` (`xor bl, bl; nop`) |
| `0x1919e1` | `KeyboardLayoutPositionEnabled_full_floating` | `0F 97 45 B8` (`seta byte ptr [rbp - 0x48]`) | `C6 45 B8 00` (`mov byte ptr [rbp - 0x48], 0`) |
| `0x5da936` | `controller` / `KeyboardLayoutPositionEnabled_wide_floating` | `0F 97 C3` (`seta bl`) | `30 DB 90` (`xor bl, bl; nop`) |

Pattern before each `seta`:

```asm
call     0x180038e78          ; GetMonitorDiagonalInches() -> xmm0
movaps   xmm6, xmm0
mov      rcx, rbx
call     0x18000caa0
ucomisd  xmm6, [0.0]          ; 66 0F 2E 35 disp32
jp       +0x0a                ; 7A 0A
jne      +0x08                ; 75 08
movsd    xmm6, [12.0]         ; F2 0F 10 35 disp32 (fallback when display reports 0")
comisd   xmm6, [18.0]         ; 66 0F 2F 35 disp32
seta     <target>             ; 0F 97 ...
```

The `0.0 -> 12.0` fallback explains why monitors that report `0 x 0 cm` in EDID still allow Docked mode.

### Why patch the three `seta` instructions instead of `GetMonitorDiagonalInches`?

Other functions inside `TextInput.dll` also consume monitor diagonal size (e.g., `14 / 16 / 18 / 20"` size bucketing around RVA `0x13ec8`). Overriding `GetMonitorDiagonalInches` globally to `12.0` can change keyboard height/key scaling buckets on larger displays. Patching only the three `> 18.0` comparisons leaves physical scaling untouched.

---

## 2. Why RDP Always Triggers the 18" Limit

Measured in an active RDP session (`SM_REMOTESESSION = 1`):

- `HORZRES x VERTRES`: `914 x 1421`
- `LOGPIXELSX / LOGPIXELSY`: `96 x 96`
- `GetDpiForMonitor` (Effective): `96 x 96`
- **`GDI HORZSIZE x VERTSIZE`**: **`1000mm x 1000mm`** (`sqrt(1000^2 + 1000^2) / 25.4 = 55.68"`)
- `GetMonitorDiagonalInches` observed in `TextInputHost.exe`: **`56.20"`**

`WmiMonitorBasicDisplayParams` contains no monitor entry for the RDP virtual display, so EDID overrides cannot fix this case.

---

## 3. Undocumented `OverrideMonitorSize` Setting

Both `InputApp.dll` and `TextInput.dll` contain a built-in override setting:

- `InputApp.dll` (RVA `0x604c9`–`0x6061b`): Checks `HasKey(L"OverrideMonitorSize")`, reads it as a `double`, and if `> 0.0` and finite, passes it to `DefaultPerViewPlatformAdapter::OverrideMonitorDiagonalInches::set` (`TextInput.dll` RVA `0x632540`).
- `TextInput.dll`: `OverrideMonitorSize` is listed in the 110-entry sorted `ShellPreference` whitelist table (`0x7b1210`, referenced from `SettingsManager.cpp` with assertion string `unknown shellpreference:%ls`).
- Backing store: `SettingsManager` / `FastLocalSettings` uses `Windows.Storage.ApplicationData.LocalSettings` (`%LOCALAPPDATA%\Packages\MicrosoftWindows.Client.CBS_cw5n1h2txyewy\Settings\settings.dat`), which is locked by the kernel and protected CBS processes (`TextInputHost.exe`, `SearchHost.exe`, `CrossDeviceResume.exe`) at runtime.

Because editing `settings.dat` requires offline access (e.g., WinRE/PE), runtime patching via Windhawk is significantly safer and easier to toggle/revert.

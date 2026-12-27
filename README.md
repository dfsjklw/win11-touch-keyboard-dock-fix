# Windows 11 Touch Keyboard Docked Mode Fix (18-Inch Limit & RDP)

Restore the missing **Docked mode** button on the **Windows 11 touch keyboard** (`TextInputHost.exe` / `TabTip.exe`) on **18-inch and larger monitors** and in **Remote Desktop (RDP)** sessions — **without modifying EDID, registry hives, or system files on disk**.

> **解决 Windows 11 虚拟触摸键盘在 18 英寸以上显示器及 RDP 远程桌面中无法启用停靠模式（Docked Mode）的问题。**  
> 无需修改 EDID、无需修改系统文件或注册表，通过 Windhawk 仅精准热补丁 `TextInput.dll` 中的三处 `> 18.0"` 停靠/浮动判断。

---

## Why This Happens / 问题原因

1. **Hardcoded 18-inch threshold in `TextInput.dll`**:  
   Windows 11 compares the reported monitor diagonal size against `18.0` inches in three places inside `TextInput.dll` (`KeyboardLayoutPositionEnabled_wide_floating`, `KeyboardLayoutPositionEnabled_full_floating`, and the controller layout check). When `diagonal > 18.0`, Docked mode is disabled and only Floating mode is allowed.
   - If a display reports `0.0"`, Windows falls back to `12.0"`, which is why some displays without EDID dimensions still allow docking.
2. **Why RDP is always stuck in Floating mode (no EDID to override)**:  
   In Remote Desktop sessions (`SM_REMOTESESSION = 1`), the RDP virtual display driver reports hardcoded physical dimensions of **`HORZSIZE = 1000mm`, `VERTSIZE = 1000mm`** (~`55.68"` diagonal; observed as `56.20"` inside `TextInput.dll`). Even if you connect from a small phone or tablet, Windows treats the RDP display as a 56-inch monitor and hides Docked mode.

The commonly suggested **EDID override** workaround cannot fix RDP sessions because RDP has no physical EDID.

---

## Solution: Targeted Windhawk Mod

[`force-docked-touch-keyboard.wh.cpp`](./force-docked-touch-keyboard.wh.cpp) is a lightweight [Windhawk](https://windhawk.net/) mod injected into `TextInputHost.exe`:

- **Targeted patching only**: Unlike spoofing `GetMonitorDiagonalInches` globally (which can distort keyboard height/scaling buckets), this mod leaves `GetMonitorDiagonalInches` unmodified and patches only the three `seta` instructions right after the `ucomisd 0.0 -> fallback 12.0 -> comisd 18.0` checks.
- **Double-constant verified**: Patterns verify the actual referenced IEEE-754 `double` constants (`0.0`, `12.0`, `18.0`) instead of relying on hardcoded RVAs.
- **Clean unload**: Original bytes are restored in `Wh_ModUninit()`.
- **Deduplicated logging**: Optional pass-through observer on `GetMonitorDiagonalInches` logs only when the reported value changes.
- **RDP-only by default**: `OnlyInRemoteSession` defaults to `true`. Set it to `false` if you also want Docked mode on physical >=18" monitors.

---

## Installation / 安装步骤

1. Install [Windhawk](https://windhawk.net/) (or run via `winget`):
   ```powershell
   winget install RamenSoftware.Windhawk
   ```
2. Open Windhawk → **Create a new mod** → replace the template with the contents of [`force-docked-touch-keyboard.wh.cpp`](./force-docked-touch-keyboard.wh.cpp).
3. Click **Compile Mod** → **Exit Editing Mode** and enable the mod.
4. Restart `TextInputHost.exe` (Windows automatically respawns it):
   ```powershell
   Stop-Process -Name TextInputHost -Force
   ```
5. Open the touch keyboard and verify that **Docked mode** is available.

### Settings / 设置项

| Setting | Default | Description |
| :--- | :--- | :--- |
| `OnlyInRemoteSession` | `true` | Apply patches only when `SM_REMOTESESSION != 0` (RDP sessions). Set to `false` to also enable Docked mode on physical >=18" monitors. |
| `LogDiagonalChanges` | `true` | Attach a pass-through observer to `GetMonitorDiagonalInches` that logs only when the diagonal size changes (never alters the value). |

---

## Reverse Engineering Notes

See [`docs/reverse-engineering.md`](./docs/reverse-engineering.md) for the exact disassembly findings on **Windows 11 Pro 25H2 (`Build 26200.8655`)**, including:
- The three `> 18.0` dock/float checks in `TextInput.dll`
- The undocumented `OverrideMonitorSize` (`ShellPreference`) setting in `InputApp.dll` / `TextInput.dll` and why `settings.dat` cannot be easily modified while CBS processes run
- Measured RDP `GDI HORZSIZE/VERTSIZE` (`1000mm x 1000mm`) values

---

## Tested Environment & Limitations / 已测环境与局限性

- **Tested on**: Windows 11 Pro 25H2 (`Build 26200.8655`), `C:\Windows\SystemApps\MicrosoftWindows.Client.CBS_cw5n1h2txyewy\TextInputHost.exe`
- **Limitations**:
  - Relies on instruction patterns inside `TextInput.dll`; major Windows feature updates that rewrite those functions may require updating the signature.
  - Only targets `TextInputHost.exe`; does not cover the lock-screen / logon keyboard (`LogonUI.exe` / `TextInputExtensions.dll`).
  - Requires Windhawk running in the background.
  - No Windows binaries are included in this repository.

---

## Keywords

Windows 11 touch keyboard dock mode missing, Windows 11 virtual keyboard floating only, 18 inch limit, RDP touch keyboard dock, Remote Desktop touch keyboard docked mode, `TextInputHost.exe`, `TextInput.dll`, `TabTip.exe`, `OverrideMonitorSize`, `1000mm x 1000mm`, Windhawk mod.

## License

[MIT](./LICENSE)

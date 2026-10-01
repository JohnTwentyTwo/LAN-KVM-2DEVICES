# LAN KVM - 2 Devices (Ultra-Minimal Keyboard/Mouse Switcher)

Zero-overhead, low-latency keyboard and mouse sharing between two Windows machines over local network (LAN / Wi-Fi).

[+] Forked from [sirbardo/lean_keyboard_mouse_sharing](https://github.com/sirbardo/lean_keyboard_mouse_sharing) with:
- Native PowerShell Code Signing deployment scripts for zero-dependency Windows UIAccess installation.
- Profile Manager for storing and switching between connected device IPs.
- Windows Startup integration (Auto-Start on boot) for both Sender and Receiver.

---

## Technical Specifications & Architecture

| Component | Specification / Behavior |
|---|---|
| Input Transport | UDP Port `7777` (direct packets, zero-buffering) |
| Clipboard Sync | TCP Port `7778` (short-lived on toggle boundary, text & image support up to 1GB) |
| Mouse Capture | Raw Input API (source) + Absolute coordinates injection (receiver) |
| Keyboard Capture | Low-level Keyboard Hook (`WH_KEYBOARD_LL`) |
| UAC Handling | UIAccess enabled (`uiAccess="true"` in manifest) |
| Idle Resource Usage | ~0% CPU, < 1 MB RAM, no active polling or background capture threads |
| Default Toggle Hotkey | `ALT + 1` |

```
[ Primary PC (Sender) ]                  [ Target PC / Laptop (Receiver) ]
    │                                                    │
    ├── Raw Input & Keyboard Capture                     │
    ├── [UDP : 7777] Input Stream  ────────────────────> ├── Input Injection (SendInput)
    └── [TCP : 7778] Clipboard Data <──────────────────> └── Clipboard Sync On Toggle
```

---

## Quick Setup Guide / Hướng Dẫn Cài Đặt

### 1. On Target Machine / Laptop (Receiver - Máy Nhận)

The receiver application runs windowless in the background and requires UIAccess to interact with elevated UAC dialogs.

1. Copy `receiver.exe`, `setup_receiver.ps1`, and `cai_dat_receiver.bat` to the target laptop.
2. Right-click **`cai_dat_receiver.bat`** and select **Run as Administrator**.
3. The script automatically:
   - Generates a local self-signed Code Signing Certificate using native PowerShell (`New-SelfSignedCertificate`).
   - Trusts the certificate into `LocalMachine\Root` and `LocalMachine\TrustedPublisher`.
   - Digitally signs `receiver.exe` using `Set-AuthenticodeSignature` (bypassing the need for Windows SDK / `signtool.exe` and eliminating the `A referral was returned from the server` error).
   - Deploys `receiver.exe` into `C:\Program Files\KMReceiver\`.
   - Registers a startup shortcut in `shell:startup` for automatic execution on boot.

---

### 2. On Main PC (Sender - Máy Điều Khiển)

1. Find the target laptop's local IPv4 address (run `ipconfig` on the laptop, e.g. `192.168.1.50`).
2. Run **`start_sender.bat`** for the interactive profile manager:
   - **Press `[Enter]`**: Instantly connect to the default saved IP.
   - **Select `[1-N]`**: Quick connect to any saved IP profile.
   - **Press `[N]`**: Add a new device IP and save it to profile list.
   - **Press `[A]`**: Toggle **Auto-Start on Windows boot** for Sender.
   - **Press `[H]`**: Change the global toggle hotkey.
3. Dedicated 1-click Auto-Start scripts:
   - **`bat_sender_autostart.bat`**: Enable silent auto-start on Windows login.
   - **`tat_sender_autostart.bat`**: Disable auto-start on Windows login.
4. Or run directly via terminal / command line:
   ```cmd
   sender.exe 192.168.1.50
   sender.exe 192.168.1.50 --hotkey=ALT+2
   sender.exe 192.168.1.50 --hotkey=CTRL+SHIFT+K
   ```
   Or define `sender.cfg` / `sender_profiles.json` in the directory:
   ```ini
   HOTKEY=ALT+1
   DEFAULT_IP=192.168.1.50
   ```

---

## Usage & Controls

- **`ALT + 1`** (Default): Toggle mouse and keyboard control between PC and Laptop.
- **Clipboard**: Automatically synchronized across toggle boundaries:
  - Entering target PC: Sender clipboard pushed to receiver.
  - Returning to primary PC: Receiver clipboard fetched back to sender.

---

## Firewall Requirements

Ensure Windows Firewall permits traffic on both devices:
- **UDP Port `7777`**: Inbound/Outbound for input packet streaming.
- **TCP Port `7778`**: Inbound on receiver for clipboard synchronization.

---

## Building from Source

Requires MinGW-w64 with `gcc` and `windres` added to PATH:

```cmd
build.bat
```

Generated binaries:
- `sender.exe`: Controller binary for primary PC.
- `receiver.exe`: Client binary for target PC.

---

## License

This project is licensed under the [PolyForm Noncommercial License 1.0.0](https://polyformproject.org/licenses/noncommercial/1.0.0/).
For personal and educational use.

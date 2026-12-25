# LAN KVM - 2 Devices (`KM Peer` Bidirectional)

Ultra-minimal, low-latency **bidirectional** keyboard, mouse, and clipboard sharing between two Windows machines over Tailscale / LAN.

## Features

- **Single binary (`km_peer.exe`)** running on both PC and Laptop simultaneously (sender + receiver in one process).
- **Bidirectional Control (`ALT + 1`)**: Press `ALT + 1` on either machine to control the other. Press `ALT + 1` on the controlled machine to revoke control immediately.
- **Anti-Loop Protection**: Tags injected input (`KM_INJECT_EXTRA_INFO`) and ignores injected/synthetic hook & Raw Input events.
- **System Tray Status Indicator** with live UDP heartbeat & RTT measurement:
  - **Gray**: Peer offline / waiting for Tailscale.
  - **Green**: Peer online and ready (tooltip shows real-time RTT in ms).
  - **Orange**: Currently controlling the peer.
  - **Blue**: Currently being controlled by the peer.
- **Bidirectional Clipboard Sync**: Automatically syncs text and images (up to 1 GB) on switch over TCP `7778`.
- **Wake-on-LAN (WoL) & Fast Resume**: Pressing `ALT + 1` while the peer is asleep sends a WoL Magic Packet (`PEER_MAC` in `peer.cfg`), pings faster (`500ms`), and automatically switches control once the peer wakes up (within 25s). Also available via **Wake <peer> (WoL)** in the System Tray menu. On resume from sleep, `km_peer` immediately sends a burst of heartbeat pings so the link turns green faster.
- **Zero-Touch Auto-Start + UIAccess**: Signed installer places `km_peer.exe` in `C:\Program Files\KMPeer\`, configures Windows Firewall (`UDP 7777`, `TCP 7778`), and registers Windows Startup.

## Example Topology (Tailscale / LAN)

| Device | Role | Tailscale IP | Peer IP | LAN MAC (WoL, optional) |
|---|---|---|---|---|
| `PC-A` | `pc` | `100.x.x.1` | `100.x.x.2` | `AA:BB:CC:DD:EE:01` |
| `LAPTOP-B` | `laptop` | `100.x.x.2` | `100.x.x.1` | `AA:BB:CC:DD:EE:02` |

## Quick Install (Both PC & Laptop)

Right-click **`cai_dat_peer.bat`** -> **Run as Administrator** (it will prompt for the peer IP and optional MAC), or run from an elevated PowerShell:

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File .\setup_peer.ps1 -PeerIP 100.x.x.2 -PeerMac AA:BB:CC:DD:EE:02 -PeerName LAPTOP-B -NoPause
```

The installer automatically:
1. Reuses any existing `peer.cfg` values (or prompts / uses `-PeerIP` and `-PeerMac`).
2. Stops legacy `sender.exe` / `receiver.exe` processes and removes old Startup shortcuts.
3. Creates/reuses a local Code Signing certificate and signs `C:\Program Files\KMPeer\km_peer.exe` (enables `uiAccess="true"` to control Admin/UAC windows).
4. Writes `C:\Program Files\KMPeer\peer.cfg` with the peer Tailscale IP.
5. Adds Windows Firewall rules for `UDP 7777` and `TCP 7778`.
6. Registers `KM Peer.lnk` in Startup and launches `km_peer.exe` immediately.

## Build from Source

Requires MinGW-w64 (`C:\msys64\mingw64\bin\g++.exe` and `windres.exe`):

```cmd
build.bat
```

## License

Licensed under the [PolyForm Noncommercial License 1.0.0](https://polyformproject.org/licenses/noncommercial/1.0.0/).

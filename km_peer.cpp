#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <winsock2.h>
#include <ws2tcpip.h>
#include <mswsock.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <fstream>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifndef SIO_UDP_CONNRESET
#define SIO_UDP_CONNRESET _WSAIOW(IOC_VENDOR, 12)
#endif

// ------------------------- constants ----------------------
static constexpr uint32_t PACKET_MAGIC = 0x4B4D5032; // "KMP2"
static constexpr ULONG_PTR KM_INJECT_EXTRA_INFO = 0x4B4D5032ULL;

static constexpr int DEFAULT_UDP_PORT = 7777;
static constexpr int DEFAULT_CLIP_PORT = 7778;
static constexpr int HOTKEY_ID = 1;
static constexpr uint32_t CLIP_MAX_SIZE = 1024u * 1024u * 1024u; // 1 GB
static constexpr DWORD CLIP_CONNECT_TIMEOUT_MS = 1000;
static constexpr DWORD CLIP_IO_TIMEOUT_MS = 3000;
static constexpr long CLIP_IDLE_TIMEOUT_SEC = 5;

static constexpr int64_t HEARTBEAT_INTERVAL_MS = 2000;
static constexpr int64_t WAKE_PING_INTERVAL_MS = 500;
static constexpr int64_t WAKE_WAIT_TIMEOUT_MS = 25000;
static constexpr int64_t PEER_OFFLINE_TIMEOUT_MS = 6500;
static constexpr int64_t CAPTURE_LINK_LOSS_MS = 7000;
static constexpr int64_t REMOTE_CONTROL_IDLE_MS = 15000;

static constexpr UINT WM_APP_TOGGLE = WM_APP + 1;
static constexpr UINT WM_APP_TRAY = WM_APP + 2;
static constexpr UINT WM_APP_UPDATE_TRAY = WM_APP + 3;
static constexpr UINT WM_APP_STOP_CAPTURE = WM_APP + 4;
static constexpr UINT WM_APP_SHOW_BALLOON = WM_APP + 5;
static constexpr UINT WM_APP_WAKE_SWITCH = WM_APP + 6;

static constexpr UINT TRAY_ICON_ID = 1001;
static constexpr UINT IDM_TOGGLE = 2001;
static constexpr UINT IDM_WAKE = 2006;
static constexpr UINT IDM_NOTIFY = 2002;
static constexpr UINT IDM_OPEN_CFG = 2003;
static constexpr UINT IDM_RELOAD_CFG = 2004;
static constexpr UINT IDM_EXIT = 2005;

// ------------------------- protocol -----------------------
#pragma pack(push, 1)
struct PeerPacket
{
    uint32_t magic;
    uint8_t type;
    enum Type : uint8_t
    {
        MOUSE_MOVE = 0,
        MOUSE_BUTTON = 1,
        KEYBOARD = 2,
        MOUSE_WHEEL = 3,
        HEARTBEAT_PING = 4,
        HEARTBEAT_PONG = 5,
        SESSION_START = 6,
        SESSION_STOP = 7,
        SESSION_REVOKE = 8
    };
    union
    {
        struct
        {
            int32_t x;
            int32_t y;
        } mouse_move;
        struct
        {
            uint8_t button; // 0=L, 1=R, 2=M, 3=X1, 4=X2
            uint8_t down;
        } mouse_button;
        struct
        {
            uint16_t vkCode;
            uint16_t scanCode;
            uint8_t down;
            uint8_t extended;
        } keyboard;
        struct
        {
            int32_t delta;
        } mouse_wheel;
        struct
        {
            uint64_t timestamp_us;
        } ping;
        struct
        {
            uint8_t active;
        } session;
    } data;
};

struct ClipHeader
{
    uint8_t msg_type;     // 0=CLIP_DATA, 1=CLIP_REQUEST
    uint8_t content_type; // 0=empty, 1=text(UTF-16LE), 2=image(DIB)
    uint32_t data_length;
};
#pragma pack(pop)

static constexpr uint8_t CLIP_MSG_DATA = 0;
static constexpr uint8_t CLIP_MSG_REQUEST = 1;
static constexpr uint8_t CLIP_CONTENT_EMPTY = 0;
static constexpr uint8_t CLIP_CONTENT_TEXT = 1;
static constexpr uint8_t CLIP_CONTENT_IMAGE = 2;

struct HotkeyConfig
{
    UINT modifiers = MOD_ALT;
    UINT key = '1';
    std::wstring description = L"ALT+1";
};

enum class TrayState : int
{
    Offline = 0,
    Online = 1,
    Controlling = 2,
    Controlled = 3
};

// ------------------------- globals ------------------------
static std::atomic<bool> g_running{true};
static std::atomic<bool> g_capturing{false};
static std::atomic<bool> g_remoteControlling{false};
static std::atomic<bool> g_peerOnline{false};
static std::atomic<bool> g_pendingWakeSwitch{false};
static std::atomic<int64_t> g_pendingWakeDeadlineMs{0};
static std::atomic<int> g_rttTenthsMs{-1}; // e.g., 14 => 1.4 ms
static std::atomic<int64_t> g_lastPeerSeenMs{0};
static std::atomic<int64_t> g_lastRemoteInputMs{0};

static std::atomic<bool> g_shiftDown{false};
static std::atomic<bool> g_ctrlDown{false};
static std::atomic<bool> g_altDown{false};

static std::mutex g_cfgMutex;
static HotkeyConfig g_hotkey;
static std::wstring g_configPath;
static std::wstring g_peerHostW;
static std::string g_peerHostA;
static std::wstring g_peerMacW;
static std::string g_peerMacA;
static std::wstring g_peerName = L"Peer";
static std::wstring g_localName = L"Local";
static int g_udpPort = DEFAULT_UDP_PORT;
static int g_clipPort = DEFAULT_CLIP_PORT;
static std::atomic<bool> g_notifyOnSwitch{true};

static std::mutex g_netMutex;
static SOCKET g_udpSock = INVALID_SOCKET;
static SOCKET g_clipListenSock = INVALID_SOCKET;
static sockaddr_in g_peerAddr{};
static std::atomic<bool> g_peerAddrValid{false};
static std::atomic<uint32_t> g_peerIpv4{0}; // network byte order

static HWND g_msgWnd = nullptr;
static UINT g_wmTaskbarCreated = 0;
static HHOOK g_mouseHook = nullptr;
static HHOOK g_keyHook = nullptr;
static bool g_cursorClipped = false;

static HICON g_iconOffline = nullptr;
static HICON g_iconOnline = nullptr;
static HICON g_iconControlling = nullptr;
static HICON g_iconControlled = nullptr;
static bool g_trayAdded = false;

static std::mutex g_balloonMutex;
static std::wstring g_balloonTitle;
static std::wstring g_balloonBody;

// Receiver cursor smoothing thread
static std::atomic<LONG> g_accumDx{0};
static std::atomic<LONG> g_accumDy{0};
static std::atomic<bool> g_movePending{false};
static DWORD g_cursorThreadId = 0;

// ------------------------- time helpers -------------------
static int64_t NowMs()
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

static uint64_t NowUs()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

// ------------------------- string helpers -----------------
static std::wstring TrimW(const std::wstring &s)
{
    size_t start = s.find_first_not_of(L" \t\r\n");
    if (start == std::wstring::npos)
        return L"";
    size_t end = s.find_last_not_of(L" \t\r\n");
    return s.substr(start, end - start + 1);
}

static std::string WideToUtf8(const std::wstring &w)
{
    if (w.empty())
        return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1)
        return "";
    std::string out(len - 1, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), -1, &out[0], len, nullptr, nullptr);
    return out;
}

static std::wstring Utf8ToWide(const std::string &s)
{
    if (s.empty())
        return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, nullptr, 0);
    if (len <= 1)
        return L"";
    std::wstring out(len - 1, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, &out[0], len);
    return out;
}

static std::wstring GetExeDir()
{
    wchar_t buf[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH)
        return L".";
    std::wstring path(buf, n);
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

static std::wstring GetLocalComputerNameW()
{
    wchar_t buf[MAX_COMPUTERNAME_LENGTH + 1]{};
    DWORD sz = MAX_COMPUTERNAME_LENGTH + 1;
    if (GetComputerNameW(buf, &sz))
        return std::wstring(buf, sz);
    return L"Local";
}

// ------------------------- hotkey parsing -----------------
static bool ParseHotkey(const std::wstring &hotkeyStr, HotkeyConfig &config)
{
    std::wstring str = TrimW(hotkeyStr);
    std::wstring upper = str;
    std::transform(upper.begin(), upper.end(), upper.begin(), ::towupper);

    UINT mods = 0;
    UINT key = 0;

    if (upper.find(L"CTRL") != std::wstring::npos || upper.find(L"CONTROL") != std::wstring::npos)
        mods |= MOD_CONTROL;
    if (upper.find(L"SHIFT") != std::wstring::npos)
        mods |= MOD_SHIFT;
    if (upper.find(L"ALT") != std::wstring::npos)
        mods |= MOD_ALT;
    if (upper.find(L"WIN") != std::wstring::npos)
        mods |= MOD_WIN;

    size_t lastPlus = upper.rfind(L'+');
    std::wstring keyStr = (lastPlus != std::wstring::npos) ? TrimW(upper.substr(lastPlus + 1)) : upper;

    if (keyStr.length() == 1)
    {
        wchar_t c = keyStr[0];
        if ((c >= L'0' && c <= L'9') || (c >= L'A' && c <= L'Z'))
            key = static_cast<UINT>(c);
    }
    else if (keyStr.length() == 2 && keyStr[0] == L'F' && keyStr[1] >= L'1' && keyStr[1] <= L'9')
    {
        key = VK_F1 + (keyStr[1] - L'1');
    }
    else if (keyStr.length() == 3 && keyStr[0] == L'F' && keyStr[1] == L'1' && keyStr[2] >= L'0' && keyStr[2] <= L'2')
    {
        key = VK_F10 + (keyStr[2] - L'0');
    }

    if (key == 0)
        return false;

    config.modifiers = mods;
    config.key = key;
    config.description = upper;
    return true;
}

// ------------------------- config file --------------------
static bool LoadConfigFile()
{
    std::ifstream file(WideToUtf8(g_configPath));
    if (!file.is_open())
        return false;

    std::lock_guard<std::mutex> lock(g_cfgMutex);
    std::string lineA;
    while (std::getline(file, lineA))
    {
        // Strip UTF-8 BOM if present
        if (lineA.size() >= 3 &&
            static_cast<unsigned char>(lineA[0]) == 0xEF &&
            static_cast<unsigned char>(lineA[1]) == 0xBB &&
            static_cast<unsigned char>(lineA[2]) == 0xBF)
        {
            lineA.erase(0, 3);
        }

        std::wstring line = TrimW(Utf8ToWide(lineA));
        if (line.empty() || line[0] == L'#' || line[0] == L';')
            continue;

        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos)
            continue;

        std::wstring key = TrimW(line.substr(0, eq));
        std::wstring val = TrimW(line.substr(eq + 1));
        std::transform(key.begin(), key.end(), key.begin(), ::towupper);

        if (key == L"PEER_IP" || key == L"DEFAULT_IP" || key == L"TARGET_IP")
        {
            g_peerHostW = val;
            g_peerHostA = WideToUtf8(val);
        }
        else if (key == L"PEER_MAC")
        {
            g_peerMacW = val;
            g_peerMacA = WideToUtf8(val);
        }
        else if (key == L"PEER_NAME")
        {
            if (!val.empty())
                g_peerName = val;
        }
        else if (key == L"LOCAL_NAME")
        {
            if (!val.empty())
                g_localName = val;
        }
        else if (key == L"HOTKEY")
        {
            HotkeyConfig hk;
            if (ParseHotkey(val, hk))
                g_hotkey = hk;
        }
        else if (key == L"NOTIFY_ON_SWITCH")
        {
            g_notifyOnSwitch.store(val == L"1" || val == L"true" || val == L"TRUE", std::memory_order_relaxed);
        }
        else if (key == L"PORT")
        {
            int p = _wtoi(val.c_str());
            if (p > 0 && p < 65536)
                g_udpPort = p;
        }
        else if (key == L"CLIP_PORT")
        {
            int p = _wtoi(val.c_str());
            if (p > 0 && p < 65536)
                g_clipPort = p;
        }
    }
    return true;
}

static void SaveConfigFile()
{
    std::lock_guard<std::mutex> lock(g_cfgMutex);
    std::ofstream out(WideToUtf8(g_configPath), std::ios::trunc);
    if (!out.is_open())
        return;
    out << "# KM Peer bidirectional configuration\n";
    out << "LOCAL_NAME=" << WideToUtf8(g_localName) << "\n";
    out << "PEER_NAME=" << WideToUtf8(g_peerName) << "\n";
    out << "PEER_IP=" << g_peerHostA << "\n";
    out << "PEER_MAC=" << g_peerMacA << "\n";
    out << "HOTKEY=" << WideToUtf8(g_hotkey.description) << "\n";
    out << "NOTIFY_ON_SWITCH=" << (g_notifyOnSwitch.load() ? "1" : "0") << "\n";
    out << "PORT=" << g_udpPort << "\n";
    out << "CLIP_PORT=" << g_clipPort << "\n";
}

// ------------------------- network helpers ----------------
static bool ResolvePeerAddress()
{
    std::string host;
    int port = DEFAULT_UDP_PORT;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        host = g_peerHostA;
        port = g_udpPort;
    }

    if (host.empty())
    {
        g_peerAddrValid.store(false, std::memory_order_release);
        g_peerIpv4.store(0, std::memory_order_release);
        return false;
    }

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(static_cast<uint16_t>(port));

    if (inet_pton(AF_INET, host.c_str(), &addr.sin_addr) != 1)
    {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        hints.ai_socktype = SOCK_DGRAM;
        hints.ai_protocol = IPPROTO_UDP;
        addrinfo *res = nullptr;
        if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res)
            return false;
        addr.sin_addr = reinterpret_cast<sockaddr_in *>(res->ai_addr)->sin_addr;
        freeaddrinfo(res);
    }

    {
        std::lock_guard<std::mutex> lock(g_netMutex);
        g_peerAddr = addr;
    }
    g_peerIpv4.store(addr.sin_addr.s_addr, std::memory_order_release);
    g_peerAddrValid.store(true, std::memory_order_release);
    return true;
}

static void SendUdpPacket(const PeerPacket &pkt)
{
    if (!g_peerAddrValid.load(std::memory_order_acquire))
        return;

    sockaddr_in target{};
    SOCKET sock = INVALID_SOCKET;
    {
        std::lock_guard<std::mutex> lock(g_netMutex);
        sock = g_udpSock;
        target = g_peerAddr;
    }
    if (sock == INVALID_SOCKET)
        return;

    sendto(sock, reinterpret_cast<const char *>(&pkt), sizeof(pkt), 0,
           reinterpret_cast<const sockaddr *>(&target), sizeof(target));
}

static void SendControlSignal(uint8_t type, uint8_t active = 0, int repeat = 3)
{
    PeerPacket p{};
    p.magic = PACKET_MAGIC;
    p.type = type;
    p.data.session.active = active;
    for (int i = 0; i < repeat; ++i)
        SendUdpPacket(p);
}

static void SendHeartbeatPing()
{
    if (!g_peerAddrValid.load(std::memory_order_acquire))
        ResolvePeerAddress();
    if (!g_peerAddrValid.load(std::memory_order_acquire))
        return;

    PeerPacket ping{};
    ping.magic = PACKET_MAGIC;
    ping.type = PeerPacket::HEARTBEAT_PING;
    ping.data.ping.timestamp_us = NowUs();
    SendUdpPacket(ping);
}

static bool ParseMacAddress(const std::string &macStr, uint8_t outMac[6])
{
    std::string hex;
    hex.reserve(12);
    for (char c : macStr)
    {
        if ((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))
            hex.push_back(c);
        else if (c == ':' || c == '-' || c == '.' || c == ' ')
            continue;
        else
            return false;
    }
    if (hex.size() != 12)
        return false;

    for (int i = 0; i < 6; ++i)
    {
        unsigned int val = 0;
        if (sscanf(hex.c_str() + i * 2, "%2x", &val) != 1)
            return false;
        outMac[i] = static_cast<uint8_t>(val);
    }
    return true;
}

static bool HasValidPeerMac()
{
    std::string mac;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        mac = g_peerMacA;
    }
    uint8_t tmp[6]{};
    return ParseMacAddress(mac, tmp);
}

static bool SendWakeOnLan()
{
    std::string macStr;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        macStr = g_peerMacA;
    }

    uint8_t mac[6]{};
    if (!ParseMacAddress(macStr, mac))
        return false;

    // Magic Packet: 6x 0xFF followed by 16 repetitions of peer MAC (102 bytes)
    uint8_t magic[102]{};
    memset(magic, 0xFF, 6);
    for (int i = 0; i < 16; ++i)
        memcpy(magic + 6 + i * 6, mac, 6);

    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET)
        return false;

    BOOL bcast = TRUE;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char *>(&bcast), sizeof(bcast));

    auto sendToTarget = [&](const char *ip, uint16_t port) {
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_port = htons(port);
        if (inet_pton(AF_INET, ip, &addr.sin_addr) == 1)
        {
            sendto(s, reinterpret_cast<const char *>(magic), sizeof(magic), 0,
                   reinterpret_cast<const sockaddr *>(&addr), sizeof(addr));
        }
    };

    // Global broadcast + common LAN /24 directed broadcast on WoL ports 9 and 7
    sendToTarget("255.255.255.255", 9);
    sendToTarget("255.255.255.255", 7);

    // Also try directed broadcast derived from local host IPv4 addresses
    char hostname[256]{};
    if (gethostname(hostname, sizeof(hostname)) == 0)
    {
        addrinfo hints{};
        hints.ai_family = AF_INET;
        addrinfo *res = nullptr;
        if (getaddrinfo(hostname, nullptr, &hints, &res) == 0 && res)
        {
            for (addrinfo *p = res; p; p = p->ai_next)
            {
                sockaddr_in *sin = reinterpret_cast<sockaddr_in *>(p->ai_addr);
                uint32_t ipHost = ntohl(sin->sin_addr.s_addr);
                // Only send directed broadcast for private RFC1918 LAN ranges (skip Tailscale 100.64.0.0/10)
                bool isPrivate = ((ipHost & 0xFF000000u) == 0x0A000000u) ||
                                 ((ipHost & 0xFFF00000u) == 0xAC100000u) ||
                                 ((ipHost & 0xFFFF0000u) == 0xC0A80000u);
                if (!isPrivate)
                    continue;

                sockaddr_in bAddr{};
                bAddr.sin_family = AF_INET;
                bAddr.sin_addr.s_addr = htonl((ipHost & 0xFFFFFF00u) | 0x000000FFu);
                bAddr.sin_port = htons(9);
                sendto(s, reinterpret_cast<const char *>(magic), sizeof(magic), 0,
                       reinterpret_cast<const sockaddr *>(&bAddr), sizeof(bAddr));
                bAddr.sin_port = htons(7);
                sendto(s, reinterpret_cast<const char *>(magic), sizeof(magic), 0,
                       reinterpret_cast<const sockaddr *>(&bAddr), sizeof(bAddr));
            }
            freeaddrinfo(res);
        }
    }

    closesocket(s);
    return true;
}

static void TriggerResumeBurst()
{
    std::thread([]() {
        const int delaysMs[] = {0, 800, 1800, 3200};
        for (int d : delaysMs)
        {
            if (d > 0)
                Sleep(static_cast<DWORD>(d));
            if (!g_running.load(std::memory_order_relaxed))
                return;
            ResolvePeerAddress();
            SendHeartbeatPing();
        }
    }).detach();
}

static void QueueBalloon(const std::wstring &title, const std::wstring &body)
{
    if (!g_notifyOnSwitch.load(std::memory_order_relaxed) || !g_msgWnd)
        return;
    {
        std::lock_guard<std::mutex> lock(g_balloonMutex);
        g_balloonTitle = title;
        g_balloonBody = body;
    }
    PostMessageW(g_msgWnd, WM_APP_SHOW_BALLOON, 0, 0);
}

// ------------------------- TCP / Clipboard ----------------
static bool TcpSendAll(SOCKET s, const char *buf, int len)
{
    while (len > 0)
    {
        int sent = send(s, buf, len, 0);
        if (sent <= 0)
            return false;
        buf += sent;
        len -= sent;
    }
    return true;
}

static bool TcpRecvAll(SOCKET s, char *buf, int len)
{
    while (len > 0)
    {
        int got = recv(s, buf, len, 0);
        if (got <= 0)
            return false;
        buf += got;
        len -= got;
    }
    return true;
}

static void SetTcpTimeouts(SOCKET s, DWORD timeoutMs)
{
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, reinterpret_cast<const char *>(&timeoutMs), sizeof(timeoutMs));
}

static void ReadClipboard(uint8_t &contentType, std::vector<char> &data)
{
    contentType = CLIP_CONTENT_EMPTY;
    data.clear();

    for (int attempt = 0; attempt < 10; ++attempt)
    {
        if (OpenClipboard(nullptr))
            break;
        Sleep(50);
        if (attempt == 9)
            return;
    }

    HANDLE hDib = GetClipboardData(CF_DIB);
    if (hDib)
    {
        SIZE_T sz = GlobalSize(hDib);
        if (sz > 0 && sz <= CLIP_MAX_SIZE)
        {
            void *ptr = GlobalLock(hDib);
            if (ptr)
            {
                data.assign(static_cast<char *>(ptr), static_cast<char *>(ptr) + sz);
                GlobalUnlock(hDib);
                contentType = CLIP_CONTENT_IMAGE;
                CloseClipboard();
                return;
            }
        }
    }

    HANDLE hText = GetClipboardData(CF_UNICODETEXT);
    if (hText)
    {
        SIZE_T sz = GlobalSize(hText);
        if (sz > 0 && sz <= CLIP_MAX_SIZE)
        {
            void *ptr = GlobalLock(hText);
            if (ptr)
            {
                data.assign(static_cast<char *>(ptr), static_cast<char *>(ptr) + sz);
                GlobalUnlock(hText);
                contentType = CLIP_CONTENT_TEXT;
            }
        }
    }

    CloseClipboard();
}

static void WriteClipboard(uint8_t contentType, const std::vector<char> &data)
{
    if (contentType == CLIP_CONTENT_EMPTY || data.empty())
        return;

    for (int attempt = 0; attempt < 10; ++attempt)
    {
        if (OpenClipboard(nullptr))
            break;
        Sleep(50);
        if (attempt == 9)
            return;
    }

    EmptyClipboard();
    UINT fmt = (contentType == CLIP_CONTENT_IMAGE) ? CF_DIB : CF_UNICODETEXT;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, data.size());
    if (hMem)
    {
        void *ptr = GlobalLock(hMem);
        if (ptr)
        {
            memcpy(ptr, data.data(), data.size());
            GlobalUnlock(hMem);
            SetClipboardData(fmt, hMem);
        }
        else
        {
            GlobalFree(hMem);
        }
    }
    CloseClipboard();
}

static SOCKET ConnectClipboardSocket()
{
    uint32_t peerIp = g_peerIpv4.load(std::memory_order_acquire);
    if (peerIp == 0)
        return INVALID_SOCKET;

    SOCKET cs = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (cs == INVALID_SOCKET)
        return INVALID_SOCKET;

    u_long nonblocking = 1;
    ioctlsocket(cs, FIONBIO, &nonblocking);

    sockaddr_in clipAddr{};
    clipAddr.sin_family = AF_INET;
    clipAddr.sin_port = htons(static_cast<uint16_t>(g_clipPort));
    clipAddr.sin_addr.s_addr = peerIp;

    int rc = connect(cs, reinterpret_cast<sockaddr *>(&clipAddr), sizeof(clipAddr));
    if (rc == SOCKET_ERROR)
    {
        int err = WSAGetLastError();
        if (err != WSAEWOULDBLOCK && err != WSAEINPROGRESS && err != WSAEALREADY)
        {
            closesocket(cs);
            return INVALID_SOCKET;
        }

        fd_set wset;
        FD_ZERO(&wset);
        FD_SET(cs, &wset);
        timeval tv{
            static_cast<long>(CLIP_CONNECT_TIMEOUT_MS / 1000),
            static_cast<long>((CLIP_CONNECT_TIMEOUT_MS % 1000) * 1000)};

        if (select(0, nullptr, &wset, nullptr, &tv) <= 0)
        {
            closesocket(cs);
            return INVALID_SOCKET;
        }

        int soerr = 0;
        int soerrLen = sizeof(soerr);
        if (getsockopt(cs, SOL_SOCKET, SO_ERROR, reinterpret_cast<char *>(&soerr), &soerrLen) == SOCKET_ERROR ||
            soerr != 0)
        {
            closesocket(cs);
            return INVALID_SOCKET;
        }
    }

    u_long blocking = 0;
    ioctlsocket(cs, FIONBIO, &blocking);
    SetTcpTimeouts(cs, CLIP_IO_TIMEOUT_MS);
    return cs;
}

static void PushClipboardToPeer()
{
    uint8_t ct = CLIP_CONTENT_EMPTY;
    std::vector<char> payload;
    ReadClipboard(ct, payload);

    if (!g_running.load(std::memory_order_relaxed))
        return;

    SOCKET cs = ConnectClipboardSocket();
    if (cs == INVALID_SOCKET)
        return;

    ClipHeader hdr{};
    hdr.msg_type = CLIP_MSG_DATA;
    hdr.content_type = ct;
    hdr.data_length = static_cast<uint32_t>(payload.size());

    if (TcpSendAll(cs, reinterpret_cast<const char *>(&hdr), sizeof(hdr)) && !payload.empty())
        TcpSendAll(cs, payload.data(), static_cast<int>(payload.size()));

    closesocket(cs);
}

static void PullClipboardFromPeer()
{
    SOCKET cs = ConnectClipboardSocket();
    if (cs == INVALID_SOCKET)
        return;

    ClipHeader hdr{};
    hdr.msg_type = CLIP_MSG_REQUEST;
    hdr.content_type = CLIP_CONTENT_EMPTY;
    hdr.data_length = 0;

    uint8_t respType = CLIP_CONTENT_EMPTY;
    std::vector<char> clipData;
    bool got = false;

    if (TcpSendAll(cs, reinterpret_cast<const char *>(&hdr), sizeof(hdr)))
    {
        ClipHeader resp{};
        if (TcpRecvAll(cs, reinterpret_cast<char *>(&resp), sizeof(resp)) &&
            resp.msg_type == CLIP_MSG_DATA &&
            resp.data_length <= CLIP_MAX_SIZE)
        {
            clipData.resize(resp.data_length);
            if (resp.data_length == 0 ||
                TcpRecvAll(cs, clipData.data(), static_cast<int>(resp.data_length)))
            {
                respType = resp.content_type;
                got = true;
            }
        }
    }

    closesocket(cs);

    if (got && g_running.load(std::memory_order_relaxed))
        WriteClipboard(respType, clipData);
}

static void ClipboardServerThread()
{
    SOCKET listenSock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (listenSock == INVALID_SOCKET)
        return;

    int opt = 1;
    setsockopt(listenSock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&opt), sizeof(opt));

    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = INADDR_ANY;
    addr.sin_port = htons(static_cast<uint16_t>(g_clipPort));

    if (bind(listenSock, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == SOCKET_ERROR ||
        listen(listenSock, SOMAXCONN) == SOCKET_ERROR)
    {
        closesocket(listenSock);
        return;
    }

    g_clipListenSock = listenSock;

    while (g_running.load(std::memory_order_relaxed))
    {
        fd_set rset;
        FD_ZERO(&rset);
        FD_SET(listenSock, &rset);
        timeval tv{1, 0};

        if (select(0, &rset, nullptr, nullptr, &tv) <= 0)
            continue;

        sockaddr_in clientAddr{};
        int clientLen = sizeof(clientAddr);
        SOCKET client = accept(listenSock, reinterpret_cast<sockaddr *>(&clientAddr), &clientLen);
        if (client == INVALID_SOCKET)
            continue;

        // Only accept clipboard traffic from configured peer IP
        uint32_t expectedIp = g_peerIpv4.load(std::memory_order_acquire);
        if (expectedIp != 0 && clientAddr.sin_addr.s_addr != expectedIp)
        {
            closesocket(client);
            continue;
        }

        SetTcpTimeouts(client, CLIP_IO_TIMEOUT_MS);

        fd_set cset;
        FD_ZERO(&cset);
        FD_SET(client, &cset);
        timeval ctv{CLIP_IDLE_TIMEOUT_SEC, 0};

        if (select(0, &cset, nullptr, nullptr, &ctv) > 0)
        {
            ClipHeader hdr{};
            if (TcpRecvAll(client, reinterpret_cast<char *>(&hdr), sizeof(hdr)))
            {
                if (hdr.msg_type == CLIP_MSG_DATA && hdr.data_length <= CLIP_MAX_SIZE)
                {
                    std::vector<char> clipData(hdr.data_length);
                    if (hdr.data_length == 0 ||
                        TcpRecvAll(client, clipData.data(), static_cast<int>(hdr.data_length)))
                    {
                        WriteClipboard(hdr.content_type, clipData);
                    }
                }
                else if (hdr.msg_type == CLIP_MSG_REQUEST)
                {
                    uint8_t ct = CLIP_CONTENT_EMPTY;
                    std::vector<char> clipData;
                    ReadClipboard(ct, clipData);

                    ClipHeader resp{};
                    resp.msg_type = CLIP_MSG_DATA;
                    resp.content_type = ct;
                    resp.data_length = static_cast<uint32_t>(clipData.size());

                    if (TcpSendAll(client, reinterpret_cast<const char *>(&resp), sizeof(resp)) && !clipData.empty())
                        TcpSendAll(client, clipData.data(), static_cast<int>(clipData.size()));
                }
            }
        }

        closesocket(client);
    }

    closesocket(listenSock);
    g_clipListenSock = INVALID_SOCKET;
}

// ------------------------- receiver input injection -------
static inline LONG ToAbsCoord(LONG pixel, int origin, int span)
{
    if (span <= 1)
        return 0;
    double norm = static_cast<double>(pixel - origin) * 65535.0 / static_cast<double>(span - 1);
    if (norm < 0.0)
        norm = 0.0;
    if (norm > 65535.0)
        norm = 65535.0;
    return static_cast<LONG>(norm + 0.5);
}

static void SendAbsMouse(LONG tx, LONG ty)
{
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);

    if (vw > 0)
        tx = std::max<LONG>(vx, std::min<LONG>(tx, vx + vw - 1));
    if (vh > 0)
        ty = std::max<LONG>(vy, std::min<LONG>(ty, vy + vh - 1));

    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = ToAbsCoord(tx, vx, vw);
    in.mi.dy = ToAbsCoord(ty, vy, vh);
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    in.mi.dwExtraInfo = KM_INJECT_EXTRA_INFO;

    SendInput(1, &in, sizeof(in));
}

static void CursorMoveOnce()
{
    LONG dx = g_accumDx.exchange(0, std::memory_order_acq_rel);
    LONG dy = g_accumDy.exchange(0, std::memory_order_acq_rel);
    if (dx == 0 && dy == 0)
        return;

    POINT p{};
    GetCursorPos(&p);
    SendAbsMouse(p.x + dx, p.y + dy);
}

static DWORD WINAPI CursorThreadProc(LPVOID)
{
    MSG msg;
    g_cursorThreadId = GetCurrentThreadId();
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    PeekMessageW(&msg, nullptr, 0, 0, PM_NOREMOVE);

    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        if (msg.message == WM_USER)
        {
            CursorMoveOnce();
            g_movePending.store(false, std::memory_order_release);
            if (g_accumDx.load(std::memory_order_relaxed) ||
                g_accumDy.load(std::memory_order_relaxed))
            {
                g_movePending.store(true, std::memory_order_relaxed);
                PostThreadMessageW(g_cursorThreadId, WM_USER, 0, 0);
            }
        }
    }
    return 0;
}

static void InjectInputPacket(const PeerPacket &pkt)
{
    switch (pkt.type)
    {
    case PeerPacket::MOUSE_MOVE:
    {
        g_accumDx.fetch_add(pkt.data.mouse_move.x, std::memory_order_relaxed);
        g_accumDy.fetch_add(pkt.data.mouse_move.y, std::memory_order_relaxed);
        bool expected = false;
        if (g_movePending.compare_exchange_strong(expected, true, std::memory_order_acq_rel))
        {
            if (g_cursorThreadId != 0 && !PostThreadMessageW(g_cursorThreadId, WM_USER, 0, 0))
            {
                Sleep(0);
                PostThreadMessageW(g_cursorThreadId, WM_USER, 0, 0);
            }
        }
        break;
    }

    case PeerPacket::MOUSE_BUTTON:
    {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwExtraInfo = KM_INJECT_EXTRA_INFO;
        const bool down = pkt.data.mouse_button.down != 0;
        switch (pkt.data.mouse_button.button)
        {
        case 0:
            input.mi.dwFlags = down ? MOUSEEVENTF_LEFTDOWN : MOUSEEVENTF_LEFTUP;
            break;
        case 1:
            input.mi.dwFlags = down ? MOUSEEVENTF_RIGHTDOWN : MOUSEEVENTF_RIGHTUP;
            break;
        case 2:
            input.mi.dwFlags = down ? MOUSEEVENTF_MIDDLEDOWN : MOUSEEVENTF_MIDDLEUP;
            break;
        case 3:
            input.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
            input.mi.mouseData = XBUTTON1;
            break;
        case 4:
            input.mi.dwFlags = down ? MOUSEEVENTF_XDOWN : MOUSEEVENTF_XUP;
            input.mi.mouseData = XBUTTON2;
            break;
        default:
            return;
        }
        SendInput(1, &input, sizeof(INPUT));
        break;
    }

    case PeerPacket::KEYBOARD:
    {
        INPUT input{};
        input.type = INPUT_KEYBOARD;
        input.ki.wVk = pkt.data.keyboard.vkCode;
        input.ki.wScan = pkt.data.keyboard.scanCode;
        input.ki.dwFlags = (pkt.data.keyboard.down ? 0 : KEYEVENTF_KEYUP) |
                           (pkt.data.keyboard.extended ? KEYEVENTF_EXTENDEDKEY : 0);
        input.ki.dwExtraInfo = KM_INJECT_EXTRA_INFO;
        SendInput(1, &input, sizeof(INPUT));
        break;
    }

    case PeerPacket::MOUSE_WHEEL:
    {
        INPUT input{};
        input.type = INPUT_MOUSE;
        input.mi.dwFlags = MOUSEEVENTF_WHEEL;
        input.mi.mouseData = static_cast<DWORD>(pkt.data.mouse_wheel.delta);
        input.mi.dwExtraInfo = KM_INJECT_EXTRA_INFO;
        SendInput(1, &input, sizeof(INPUT));
        break;
    }
    }
}

// ------------------------- sender capture & hooks ---------
static bool IsHotkeyPressed(DWORD vk)
{
    HotkeyConfig hk;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        hk = g_hotkey;
    }
    if (vk != hk.key)
        return false;

    auto keyDown = [](int k) { return (GetAsyncKeyState(k) & 0x8000) != 0; };

    if (hk.modifiers & MOD_CONTROL)
        if (!g_ctrlDown.load(std::memory_order_relaxed) &&
            !keyDown(VK_CONTROL) && !keyDown(VK_LCONTROL) && !keyDown(VK_RCONTROL))
            return false;

    if (hk.modifiers & MOD_SHIFT)
        if (!g_shiftDown.load(std::memory_order_relaxed) &&
            !keyDown(VK_SHIFT) && !keyDown(VK_LSHIFT) && !keyDown(VK_RSHIFT))
            return false;

    if (hk.modifiers & MOD_ALT)
        if (!g_altDown.load(std::memory_order_relaxed) &&
            !keyDown(VK_MENU) && !keyDown(VK_LMENU) && !keyDown(VK_RMENU))
            return false;

    if (hk.modifiers & MOD_WIN)
        if (!keyDown(VK_LWIN) && !keyDown(VK_RWIN))
            return false;

    return true;
}

static LRESULT CALLBACK LLKbdHook(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode < 0)
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    if (!g_capturing.load(std::memory_order_relaxed))
        return CallNextHookEx(nullptr, nCode, wParam, lParam);

    const KBDLLHOOKSTRUCT *k = reinterpret_cast<const KBDLLHOOKSTRUCT *>(lParam);
    // Ignore injected events (loop prevention + our own key-up cleanup)
    if ((k->flags & LLKHF_INJECTED) || k->dwExtraInfo == KM_INJECT_EXTRA_INFO)
        return CallNextHookEx(nullptr, nCode, wParam, lParam);

    const bool isDown = (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN);
    const DWORD vk = k->vkCode;

    if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT)
        g_shiftDown.store(isDown, std::memory_order_relaxed);
    else if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL)
        g_ctrlDown.store(isDown, std::memory_order_relaxed);
    else if (vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU)
        g_altDown.store(isDown, std::memory_order_relaxed);

    if (isDown && IsHotkeyPressed(vk))
    {
        PostMessageW(g_msgWnd, WM_APP_TOGGLE, 0, 0);
        return 1;
    }

    PeerPacket p{};
    p.magic = PACKET_MAGIC;
    p.type = PeerPacket::KEYBOARD;
    p.data.keyboard.vkCode = static_cast<uint16_t>(vk);
    p.data.keyboard.scanCode = static_cast<uint16_t>(k->scanCode);
    p.data.keyboard.down = isDown ? 1 : 0;
    p.data.keyboard.extended = (k->flags & LLKHF_EXTENDED) ? 1 : 0;
    SendUdpPacket(p);

    return 1;
}

static LRESULT CALLBACK LLMouHook(int nCode, WPARAM wParam, LPARAM lParam)
{
    if (nCode < 0)
        return CallNextHookEx(nullptr, nCode, wParam, lParam);
    if (!g_capturing.load(std::memory_order_relaxed))
        return CallNextHookEx(nullptr, nCode, wParam, lParam);

    const MSLLHOOKSTRUCT *m = reinterpret_cast<const MSLLHOOKSTRUCT *>(lParam);
    if ((m->flags & LLMHF_INJECTED) || m->dwExtraInfo == KM_INJECT_EXTRA_INFO)
        return CallNextHookEx(nullptr, nCode, wParam, lParam);

    return 1;
}

static void ClipCursor1x1(bool enable)
{
    if (enable && !g_cursorClipped)
    {
        POINT c{};
        GetCursorPos(&c);
        RECT r{c.x, c.y, c.x + 1, c.y + 1};
        ClipCursor(&r);
        g_cursorClipped = true;
    }
    else if (!enable && g_cursorClipped)
    {
        ClipCursor(nullptr);
        g_cursorClipped = false;
    }
}

static void ReleaseLocalModifiers()
{
    INPUT ins[3]{};
    const WORD vks[3] = {VK_CONTROL, VK_SHIFT, VK_MENU};
    for (int i = 0; i < 3; ++i)
    {
        ins[i].type = INPUT_KEYBOARD;
        ins[i].ki.wVk = vks[i];
        ins[i].ki.dwFlags = KEYEVENTF_KEYUP;
        ins[i].ki.dwExtraInfo = KM_INJECT_EXTRA_INFO;
    }
    SendInput(3, ins, sizeof(INPUT));
    g_ctrlDown.store(false, std::memory_order_relaxed);
    g_shiftDown.store(false, std::memory_order_relaxed);
    g_altDown.store(false, std::memory_order_relaxed);
}

static void UpdateTrayIcon();

static void StartCapture()
{
    if (!g_peerAddrValid.load(std::memory_order_acquire))
    {
        QueueBalloon(L"KM Peer", L"Peer IP chua duoc cau hinh.");
        return;
    }
    if (!g_peerOnline.load(std::memory_order_acquire))
    {
        std::wstring peer;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            peer = g_peerName + L" (" + g_peerHostW + L")";
        }
        if (HasValidPeerMac())
        {
            SendWakeOnLan();
            g_pendingWakeDeadlineMs.store(NowMs() + WAKE_WAIT_TIMEOUT_MS, std::memory_order_release);
            g_pendingWakeSwitch.store(true, std::memory_order_release);
            SendHeartbeatPing();
            UpdateTrayIcon();
            QueueBalloon(L"KM Peer - Wake-on-LAN",
                         L"Dang danh thuc " + peer + L"... se tu chuyen khi online.");
        }
        else
        {
            QueueBalloon(L"KM Peer - Offline",
                         L"Khong the ket noi toi " + peer + L". Them PEER_MAC vao peer.cfg de bat WoL.");
        }
        return;
    }

    g_pendingWakeSwitch.store(false, std::memory_order_release);

    if (g_capturing.exchange(true))
        return;

    g_remoteControlling.store(false, std::memory_order_release);
    ReleaseLocalModifiers();

    RAWINPUTDEVICE rid[1]{};
    rid[0].usUsagePage = 0x01;
    rid[0].usUsage = 0x02;
    rid[0].dwFlags = RIDEV_INPUTSINK;
    rid[0].hwndTarget = g_msgWnd;
    if (!RegisterRawInputDevices(rid, 1, sizeof(RAWINPUTDEVICE)))
    {
        g_capturing.store(false);
        return;
    }

    g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, LLMouHook, GetModuleHandleW(nullptr), 0);
    g_keyHook = SetWindowsHookExW(WH_KEYBOARD_LL, LLKbdHook, GetModuleHandleW(nullptr), 0);
    if (!g_mouseHook || !g_keyHook)
    {
        if (g_mouseHook)
        {
            UnhookWindowsHookEx(g_mouseHook);
            g_mouseHook = nullptr;
        }
        if (g_keyHook)
        {
            UnhookWindowsHookEx(g_keyHook);
            g_keyHook = nullptr;
        }
        rid[0].dwFlags = RIDEV_REMOVE;
        rid[0].hwndTarget = nullptr;
        RegisterRawInputDevices(rid, 1, sizeof(RAWINPUTDEVICE));
        g_capturing.store(false);
        return;
    }

    ClipCursor1x1(true);
    SendControlSignal(PeerPacket::SESSION_START, 1, 3);

    if (g_running.load(std::memory_order_relaxed))
        std::thread(PushClipboardToPeer).detach();

    UpdateTrayIcon();
    {
        std::wstring peer;
        std::wstring hk;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            peer = g_peerName;
            hk = g_hotkey.description;
        }
        QueueBalloon(L"KM Peer", L"Dang dieu khien " + peer + L" (nhan " + hk + L" de quay lai)");
    }
}

static void StopCapture(bool notifyPeer = true, bool pullClipboard = true)
{
    if (!g_capturing.exchange(false))
        return;

    // Release remote modifiers to prevent stuck keys
    {
        PeerPacket p{};
        p.magic = PACKET_MAGIC;
        p.type = PeerPacket::KEYBOARD;
        p.data.keyboard.down = 0;

        p.data.keyboard.vkCode = VK_CONTROL;
        SendUdpPacket(p);
        p.data.keyboard.vkCode = VK_SHIFT;
        SendUdpPacket(p);
        p.data.keyboard.vkCode = VK_MENU;
        SendUdpPacket(p);
    }

    if (notifyPeer)
        SendControlSignal(PeerPacket::SESSION_STOP, 0, 3);

    RAWINPUTDEVICE rid[1]{};
    rid[0].usUsagePage = 0x01;
    rid[0].usUsage = 0x02;
    rid[0].dwFlags = RIDEV_REMOVE;
    rid[0].hwndTarget = nullptr;
    RegisterRawInputDevices(rid, 1, sizeof(RAWINPUTDEVICE));

    if (g_mouseHook)
    {
        UnhookWindowsHookEx(g_mouseHook);
        g_mouseHook = nullptr;
    }
    if (g_keyHook)
    {
        UnhookWindowsHookEx(g_keyHook);
        g_keyHook = nullptr;
    }

    ClipCursor1x1(false);
    ReleaseLocalModifiers();

    if (pullClipboard && g_running.load(std::memory_order_relaxed))
        std::thread(PullClipboardFromPeer).detach();

    UpdateTrayIcon();
    {
        std::wstring local;
        {
            std::lock_guard<std::mutex> lock(g_cfgMutex);
            local = g_localName;
        }
        QueueBalloon(L"KM Peer", L"Da tra quyen dieu khien ve " + local);
    }
}

// ------------------------- UDP receiver & heartbeat -------
static void UdpReceiverThread()
{
    PeerPacket pkt{};
    sockaddr_in senderAddr{};
    int senderLen = sizeof(senderAddr);

    while (g_running.load(std::memory_order_relaxed))
    {
        SOCKET sock = INVALID_SOCKET;
        {
            std::lock_guard<std::mutex> lock(g_netMutex);
            sock = g_udpSock;
        }
        if (sock == INVALID_SOCKET)
            break;

        senderLen = sizeof(senderAddr);
        int n = recvfrom(sock, reinterpret_cast<char *>(&pkt), sizeof(pkt), 0,
                         reinterpret_cast<sockaddr *>(&senderAddr), &senderLen);
        if (n == SOCKET_ERROR)
        {
            int err = WSAGetLastError();
            if (err == WSAECONNRESET || err == WSAETIMEDOUT || err == WSAEWOULDBLOCK || err == WSAEINTR)
                continue;
            if (!g_running.load(std::memory_order_relaxed))
                break;
            Sleep(10);
            continue;
        }

        if (n != sizeof(PeerPacket) || pkt.magic != PACKET_MAGIC)
            continue;

        // Verify source matches configured peer
        uint32_t expectedIp = g_peerIpv4.load(std::memory_order_acquire);
        if (expectedIp != 0 && senderAddr.sin_addr.s_addr != expectedIp)
            continue;

        int64_t now = NowMs();
        bool wasOnline = g_peerOnline.exchange(true, std::memory_order_acq_rel);
        g_lastPeerSeenMs.store(now, std::memory_order_release);
        if (!wasOnline && g_msgWnd)
            PostMessageW(g_msgWnd, WM_APP_UPDATE_TRAY, 0, 0);

        if (g_pendingWakeSwitch.load(std::memory_order_acquire) && g_msgWnd)
        {
            if (now <= g_pendingWakeDeadlineMs.load(std::memory_order_acquire))
            {
                if (g_pendingWakeSwitch.exchange(false, std::memory_order_acq_rel))
                    PostMessageW(g_msgWnd, WM_APP_WAKE_SWITCH, 0, 0);
            }
            else
            {
                g_pendingWakeSwitch.store(false, std::memory_order_release);
            }
        }

        switch (pkt.type)
        {
        case PeerPacket::HEARTBEAT_PING:
        {
            PeerPacket pong{};
            pong.magic = PACKET_MAGIC;
            pong.type = PeerPacket::HEARTBEAT_PONG;
            pong.data.ping.timestamp_us = pkt.data.ping.timestamp_us;
            sendto(sock, reinterpret_cast<const char *>(&pong), sizeof(pong), 0,
                   reinterpret_cast<const sockaddr *>(&senderAddr), senderLen);
            break;
        }

        case PeerPacket::HEARTBEAT_PONG:
        {
            uint64_t curUs = NowUs();
            if (curUs >= pkt.data.ping.timestamp_us)
            {
                uint64_t diffUs = curUs - pkt.data.ping.timestamp_us;
                int tenths = static_cast<int>(diffUs / 100); // 0.1 ms precision
                if (tenths > 99999)
                    tenths = 99999;
                int prev = g_rttTenthsMs.exchange(tenths, std::memory_order_acq_rel);
                if (prev != tenths && g_msgWnd)
                    PostMessageW(g_msgWnd, WM_APP_UPDATE_TRAY, 0, 0);
            }
            break;
        }

        case PeerPacket::SESSION_START:
        {
            // Peer took control of us: if we were capturing, yield immediately
            if (g_capturing.load(std::memory_order_acquire) && g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_STOP_CAPTURE, 0, 0);

            bool prev = g_remoteControlling.exchange(true, std::memory_order_acq_rel);
            g_lastRemoteInputMs.store(now, std::memory_order_release);
            if (!prev && g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_UPDATE_TRAY, 0, 0);
            break;
        }

        case PeerPacket::SESSION_STOP:
        {
            bool prev = g_remoteControlling.exchange(false, std::memory_order_acq_rel);
            if (prev && g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_UPDATE_TRAY, 0, 0);
            break;
        }

        case PeerPacket::SESSION_REVOKE:
        {
            // Peer user pressed local hotkey to reclaim their machine
            if (g_capturing.load(std::memory_order_acquire) && g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_STOP_CAPTURE, 1, 0);
            break;
        }

        case PeerPacket::MOUSE_MOVE:
        case PeerPacket::MOUSE_BUTTON:
        case PeerPacket::KEYBOARD:
        case PeerPacket::MOUSE_WHEEL:
        {
            // Ignore incoming input while we are actively capturing (anti-loop safety)
            if (g_capturing.load(std::memory_order_acquire))
                break;

            g_lastRemoteInputMs.store(now, std::memory_order_release);
            if (!g_remoteControlling.exchange(true, std::memory_order_acq_rel) && g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_UPDATE_TRAY, 0, 0);

            InjectInputPacket(pkt);
            break;
        }
        }
    }
}

static void HeartbeatThread()
{
    int64_t lastPingMs = 0;
    while (g_running.load(std::memory_order_relaxed))
    {
        int64_t now = NowMs();
        bool waking = g_pendingWakeSwitch.load(std::memory_order_acquire);

        if (waking && now > g_pendingWakeDeadlineMs.load(std::memory_order_acquire))
        {
            g_pendingWakeSwitch.store(false, std::memory_order_release);
            waking = false;
            std::wstring peer;
            {
                std::lock_guard<std::mutex> lock(g_cfgMutex);
                peer = g_peerName;
            }
            if (g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_UPDATE_TRAY, 0, 0);
            QueueBalloon(L"KM Peer - Wake timeout",
                         peer + L" khong phan hoi sau 25s.");
        }

        int64_t pingInterval = waking ? WAKE_PING_INTERVAL_MS : HEARTBEAT_INTERVAL_MS;
        if ((now - lastPingMs) >= pingInterval)
        {
            SendHeartbeatPing();
            lastPingMs = now;
        }

        int64_t lastSeen = g_lastPeerSeenMs.load(std::memory_order_acquire);

        if (g_peerOnline.load(std::memory_order_acquire) &&
            (lastSeen == 0 || (now - lastSeen) > PEER_OFFLINE_TIMEOUT_MS))
        {
            g_peerOnline.store(false, std::memory_order_release);
            g_rttTenthsMs.store(-1, std::memory_order_release);
            g_remoteControlling.store(false, std::memory_order_release);

            if (g_capturing.load(std::memory_order_acquire) && g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_STOP_CAPTURE, 0, 0);

            if (g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_UPDATE_TRAY, 0, 0);
        }

        // Fail-safe: release capture if link drops mid-session
        if (g_capturing.load(std::memory_order_acquire) &&
            lastSeen > 0 && (now - lastSeen) > CAPTURE_LINK_LOSS_MS)
        {
            if (g_msgWnd)
                PostMessageW(g_msgWnd, WM_APP_STOP_CAPTURE, 0, 0);
        }

        // Fail-safe: clear "Controlled" badge if peer stops sending without SESSION_STOP
        if (g_remoteControlling.load(std::memory_order_acquire))
        {
            int64_t lastIn = g_lastRemoteInputMs.load(std::memory_order_acquire);
            if (lastIn > 0 && (now - lastIn) > REMOTE_CONTROL_IDLE_MS && !g_peerOnline.load(std::memory_order_acquire))
            {
                g_remoteControlling.store(false, std::memory_order_release);
                if (g_msgWnd)
                    PostMessageW(g_msgWnd, WM_APP_UPDATE_TRAY, 0, 0);
            }
        }

        Sleep(200);
    }
}

// ------------------------- tray icon rendering ------------
static HICON CreateStatusDotIcon(COLORREF fillColor, COLORREF borderColor)
{
    const int size = 32;
    BITMAPV5HEADER bi{};
    bi.bV5Size = sizeof(BITMAPV5HEADER);
    bi.bV5Width = size;
    bi.bV5Height = -size; // top-down
    bi.bV5Planes = 1;
    bi.bV5BitCount = 32;
    bi.bV5Compression = BI_BITFIELDS;
    bi.bV5RedMask = 0x00FF0000;
    bi.bV5GreenMask = 0x0000FF00;
    bi.bV5BlueMask = 0x000000FF;
    bi.bV5AlphaMask = 0xFF000000;

    void *bits = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(hdc, reinterpret_cast<BITMAPINFO *>(&bi), DIB_RGB_COLORS, &bits, nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hColor || !bits)
        return LoadIconW(nullptr, IDI_APPLICATION);

    uint32_t *px = static_cast<uint32_t *>(bits);
    const double cx = (size - 1) / 2.0;
    const double cy = (size - 1) / 2.0;
    const double outerR = 13.5;
    const double innerR = 10.5;

    const uint32_t fillArgb = 0xFF000000u | (GetRValue(fillColor) << 16) | (GetGValue(fillColor) << 8) | GetBValue(fillColor);
    const uint32_t borderArgb = 0xFF000000u | (GetRValue(borderColor) << 16) | (GetGValue(borderColor) << 8) | GetBValue(borderColor);

    for (int y = 0; y < size; ++y)
    {
        for (int x = 0; x < size; ++x)
        {
            double dx = x - cx;
            double dy = y - cy;
            double dist = std::sqrt(dx * dx + dy * dy);
            if (dist <= innerR)
                px[y * size + x] = fillArgb;
            else if (dist <= outerR)
                px[y * size + x] = borderArgb;
            else
                px[y * size + x] = 0x00000000u;
        }
    }

    HBITMAP hMask = CreateBitmap(size, size, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmMask = hMask;
    ii.hbmColor = hColor;

    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(hColor);
    DeleteObject(hMask);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

static TrayState GetCurrentTrayState()
{
    if (g_capturing.load(std::memory_order_acquire))
        return TrayState::Controlling;
    if (g_remoteControlling.load(std::memory_order_acquire))
        return TrayState::Controlled;
    if (g_peerOnline.load(std::memory_order_acquire))
        return TrayState::Online;
    return TrayState::Offline;
}

static std::wstring FormatRttW()
{
    int t = g_rttTenthsMs.load(std::memory_order_acquire);
    if (t < 0)
        return L"-- ms";
    wchar_t buf[32]{};
    swprintf(buf, 32, L"%d.%d ms", t / 10, t % 10);
    return buf;
}

static HICON IconForState(TrayState st)
{
    switch (st)
    {
    case TrayState::Online:
        return g_iconOnline;
    case TrayState::Controlling:
        return g_iconControlling;
    case TrayState::Controlled:
        return g_iconControlled;
    default:
        return g_iconOffline;
    }
}

static std::wstring BuildTooltip()
{
    std::wstring peerName, peerIp, hotkey;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        peerName = g_peerName;
        peerIp = g_peerHostW;
        hotkey = g_hotkey.description;
    }

    TrayState st = GetCurrentTrayState();
    std::wstring tip;
    switch (st)
    {
    case TrayState::Controlling:
        tip = L"KM Peer [CONTROLLING] -> " + peerName + L" (" + FormatRttW() + L") | " + hotkey;
        break;
    case TrayState::Controlled:
        tip = L"KM Peer [CONTROLLED BY] " + peerName + L" | " + hotkey + L" to revoke";
        break;
    case TrayState::Online:
        tip = L"KM Peer [ONLINE | " + FormatRttW() + L"] <-> " + peerName + L" (" + peerIp + L") | " + hotkey;
        break;
    default:
        if (g_pendingWakeSwitch.load(std::memory_order_acquire))
            tip = L"KM Peer [WAKING] " + peerName + L" (" + peerIp + L")... | " + hotkey + L" to cancel";
        else
            tip = L"KM Peer [OFFLINE] waiting for " + peerName + L" (" + peerIp + L")";
        break;
    }

    if (tip.size() >= 127)
        tip.resize(127);
    return tip;
}

static void AddOrUpdateTrayIcon(bool forceAdd)
{
    if (!g_msgWnd)
        return;

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_msgWnd;
    nid.uID = TRAY_ICON_ID;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = IconForState(GetCurrentTrayState());

    std::wstring tip = BuildTooltip();
    wcsncpy(nid.szTip, tip.c_str(), 127);
    nid.szTip[127] = L'\0';

    if (forceAdd || !g_trayAdded)
    {
        if (Shell_NotifyIconW(NIM_ADD, &nid))
            g_trayAdded = true;
    }
    else
    {
        if (!Shell_NotifyIconW(NIM_MODIFY, &nid))
        {
            if (Shell_NotifyIconW(NIM_ADD, &nid))
                g_trayAdded = true;
        }
    }
}

static void UpdateTrayIcon()
{
    AddOrUpdateTrayIcon(false);
}

static void RemoveTrayIcon()
{
    if (!g_trayAdded || !g_msgWnd)
        return;
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_msgWnd;
    nid.uID = TRAY_ICON_ID;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    g_trayAdded = false;
}

static void ShowBalloonNow()
{
    if (!g_trayAdded || !g_msgWnd)
        return;

    std::wstring title, body;
    {
        std::lock_guard<std::mutex> lock(g_balloonMutex);
        title = g_balloonTitle;
        body = g_balloonBody;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = g_msgWnd;
    nid.uID = TRAY_ICON_ID;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO | NIIF_NOSOUND;
    wcsncpy(nid.szInfoTitle, title.c_str(), 63);
    nid.szInfoTitle[63] = L'\0';
    wcsncpy(nid.szInfo, body.c_str(), 255);
    nid.szInfo[255] = L'\0';
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

static void ShowTrayMenu()
{
    std::wstring localName, peerName, peerIp, hotkey;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        localName = g_localName;
        peerName = g_peerName;
        peerIp = g_peerHostW;
        hotkey = g_hotkey.description;
    }

    TrayState st = GetCurrentTrayState();
    std::wstring statusText;
    switch (st)
    {
    case TrayState::Controlling:
        statusText = L"Status: Controlling " + peerName + L" (" + FormatRttW() + L")";
        break;
    case TrayState::Controlled:
        statusText = L"Status: Controlled by " + peerName + L" (" + FormatRttW() + L")";
        break;
    case TrayState::Online:
        statusText = L"Status: Connected (" + FormatRttW() + L")";
        break;
    default:
        statusText = L"Status: Offline (waiting for peer)";
        break;
    }

    HMENU menu = CreatePopupMenu();
    if (!menu)
        return;

    std::wstring header = L"KM Peer: " + localName + L" <-> " + peerName + L" (" + peerIp + L")";
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, header.c_str());
    AppendMenuW(menu, MF_STRING | MF_DISABLED | MF_GRAYED, 0, statusText.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);

    std::wstring toggleLabel = (st == TrayState::Controlled)
                                   ? (L"Revoke Remote Control (" + hotkey + L")")
                                   : (L"Toggle Control (" + hotkey + L")");
    AppendMenuW(menu, MF_STRING, IDM_TOGGLE, toggleLabel.c_str());

    std::wstring wakeLabel = L"Wake " + peerName + L" (WoL)";
    UINT wakeFlags = MF_STRING | (HasValidPeerMac() ? 0 : (MF_DISABLED | MF_GRAYED));
    AppendMenuW(menu, wakeFlags, IDM_WAKE, wakeLabel.c_str());

    UINT notifyFlags = MF_STRING | (g_notifyOnSwitch.load() ? MF_CHECKED : MF_UNCHECKED);
    AppendMenuW(menu, notifyFlags, IDM_NOTIFY, L"Notify on Switch");
    AppendMenuW(menu, MF_STRING, IDM_OPEN_CFG, L"Open Config (peer.cfg)");
    AppendMenuW(menu, MF_STRING, IDM_RELOAD_CFG, L"Reload Config");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Exit");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(g_msgWnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_msgWnd, nullptr);
    PostMessageW(g_msgWnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

static void RegisterCurrentHotkey()
{
    if (!g_msgWnd)
        return;
    UnregisterHotKey(g_msgWnd, HOTKEY_ID);
    HotkeyConfig hk;
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        hk = g_hotkey;
    }
    RegisterHotKey(g_msgWnd, HOTKEY_ID, hk.modifiers | MOD_NOREPEAT, hk.key);
}

static void HandleToggleAction()
{
    if (g_capturing.load(std::memory_order_acquire))
    {
        StopCapture(true, true);
    }
    else if (g_remoteControlling.load(std::memory_order_acquire))
    {
        // Local user pressed hotkey while being controlled -> revoke remote control
        SendControlSignal(PeerPacket::SESSION_REVOKE, 0, 3);
        g_remoteControlling.store(false, std::memory_order_release);
        ReleaseLocalModifiers();
        UpdateTrayIcon();
        QueueBalloon(L"KM Peer", L"Da ngat quyen dieu khien tu xa.");
    }
    else if (g_pendingWakeSwitch.load(std::memory_order_acquire) &&
             !g_peerOnline.load(std::memory_order_acquire))
    {
        g_pendingWakeSwitch.store(false, std::memory_order_release);
        UpdateTrayIcon();
        QueueBalloon(L"KM Peer", L"Da huy cho Wake-on-LAN.");
    }
    else
    {
        StartCapture();
    }
}

// ------------------------- window proc --------------------
static LRESULT CALLBACK HiddenWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
{
    if (msg == g_wmTaskbarCreated && g_wmTaskbarCreated != 0)
    {
        AddOrUpdateTrayIcon(true);
        return 0;
    }

    switch (msg)
    {
    case WM_APP_TOGGLE:
        HandleToggleAction();
        return 0;

    case WM_APP_STOP_CAPTURE:
        StopCapture(false, wParam != 0);
        return 0;

    case WM_APP_UPDATE_TRAY:
        UpdateTrayIcon();
        return 0;

    case WM_APP_SHOW_BALLOON:
        ShowBalloonNow();
        return 0;

    case WM_APP_WAKE_SWITCH:
        if (!g_capturing.load(std::memory_order_acquire) && g_peerOnline.load(std::memory_order_acquire))
            StartCapture();
        return 0;

    case WM_HOTKEY:
        if (wParam == HOTKEY_ID)
            HandleToggleAction();
        return 0;

    case WM_APP_TRAY:
        if (lParam == WM_RBUTTONUP || lParam == WM_CONTEXTMENU)
            ShowTrayMenu();
        else if (lParam == WM_LBUTTONDBLCLK)
            HandleToggleAction();
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wParam))
        {
        case IDM_TOGGLE:
            HandleToggleAction();
            break;
        case IDM_WAKE:
            if (HasValidPeerMac())
            {
                SendWakeOnLan();
                g_pendingWakeDeadlineMs.store(NowMs() + WAKE_WAIT_TIMEOUT_MS, std::memory_order_release);
                g_pendingWakeSwitch.store(true, std::memory_order_release);
                SendHeartbeatPing();
                UpdateTrayIcon();
                QueueBalloon(L"KM Peer - Wake-on-LAN", L"Da gui Magic Packet danh thuc peer.");
            }
            break;
        case IDM_NOTIFY:
            g_notifyOnSwitch.store(!g_notifyOnSwitch.load());
            SaveConfigFile();
            break;
        case IDM_OPEN_CFG:
            ShellExecuteW(nullptr, L"open", L"notepad.exe", g_configPath.c_str(), nullptr, SW_SHOWNORMAL);
            break;
        case IDM_RELOAD_CFG:
            LoadConfigFile();
            ResolvePeerAddress();
            RegisterCurrentHotkey();
            UpdateTrayIcon();
            QueueBalloon(L"KM Peer", L"Da tai lai cau hinh peer.cfg.");
            break;
        case IDM_EXIT:
            DestroyWindow(hwnd);
            break;
        }
        return 0;

    case WM_INPUT:
    {
        if (!g_capturing.load(std::memory_order_relaxed))
            return DefWindowProcW(hwnd, msg, wParam, lParam);

        UINT size = 0;
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, nullptr, &size, sizeof(RAWINPUTHEADER)) != 0 || size == 0)
            return DefWindowProcW(hwnd, msg, wParam, lParam);

        BYTE buf[1024];
        if (size > sizeof(buf))
            return DefWindowProcW(hwnd, msg, wParam, lParam);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lParam), RID_INPUT, buf, &size, sizeof(RAWINPUTHEADER)) != size)
            return DefWindowProcW(hwnd, msg, wParam, lParam);

        RAWINPUT *ri = reinterpret_cast<RAWINPUT *>(buf);
        // Ignore injected mouse raw input (hDevice == nullptr)
        if (ri->header.dwType == RIM_TYPEMOUSE && ri->header.hDevice != nullptr)
        {
            const RAWMOUSE &m = ri->data.mouse;

            if (!(m.usFlags & MOUSE_MOVE_ABSOLUTE))
            {
                int32_t dx = static_cast<int32_t>(m.lLastX);
                int32_t dy = static_cast<int32_t>(m.lLastY);
                if ((dx | dy) != 0)
                {
                    PeerPacket p{};
                    p.magic = PACKET_MAGIC;
                    p.type = PeerPacket::MOUSE_MOVE;
                    p.data.mouse_move.x = dx;
                    p.data.mouse_move.y = dy;
                    SendUdpPacket(p);
                }
            }

            const USHORT f = m.usButtonFlags;
            auto sendBtn = [](uint8_t btn, bool down) {
                PeerPacket p{};
                p.magic = PACKET_MAGIC;
                p.type = PeerPacket::MOUSE_BUTTON;
                p.data.mouse_button.button = btn;
                p.data.mouse_button.down = down ? 1 : 0;
                SendUdpPacket(p);
            };

            if (f & RI_MOUSE_LEFT_BUTTON_DOWN) sendBtn(0, true);
            if (f & RI_MOUSE_LEFT_BUTTON_UP) sendBtn(0, false);
            if (f & RI_MOUSE_RIGHT_BUTTON_DOWN) sendBtn(1, true);
            if (f & RI_MOUSE_RIGHT_BUTTON_UP) sendBtn(1, false);
            if (f & RI_MOUSE_MIDDLE_BUTTON_DOWN) sendBtn(2, true);
            if (f & RI_MOUSE_MIDDLE_BUTTON_UP) sendBtn(2, false);
            if (f & RI_MOUSE_BUTTON_4_DOWN) sendBtn(3, true);
            if (f & RI_MOUSE_BUTTON_4_UP) sendBtn(3, false);
            if (f & RI_MOUSE_BUTTON_5_DOWN) sendBtn(4, true);
            if (f & RI_MOUSE_BUTTON_5_UP) sendBtn(4, false);

            if (f & RI_MOUSE_WHEEL)
            {
                PeerPacket p{};
                p.magic = PACKET_MAGIC;
                p.type = PeerPacket::MOUSE_WHEEL;
                p.data.mouse_wheel.delta = static_cast<int32_t>(static_cast<SHORT>(m.usButtonData));
                SendUdpPacket(p);
            }
        }
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }

    case WM_POWERBROADCAST:
        if (wParam == PBT_APMRESUMEAUTOMATIC || wParam == PBT_APMRESUMESUSPEND)
        {
            TriggerResumeBurst();
            UpdateTrayIcon();
        }
        return TRUE;

    case WM_QUERYENDSESSION:
        return TRUE;

    case WM_ENDSESSION:
        if (wParam)
            StopCapture(true, false);
        return 0;

    case WM_DESTROY:
        g_running.store(false, std::memory_order_release);
        StopCapture(true, false);
        UnregisterHotKey(hwnd, HOTKEY_ID);
        RemoveTrayIcon();
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

// ------------------------- entry point --------------------
int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, LPWSTR, int)
{
    // Single-instance check
    HANDLE hMutex = CreateMutexW(nullptr, TRUE, L"Local\\KMPeerSingleInstanceMutex");
    if (hMutex && GetLastError() == ERROR_ALREADY_EXISTS)
    {
        CloseHandle(hMutex);
        return 0;
    }

    // Per-monitor V2 DPI awareness for accurate multi-monitor cursor injection
    {
        using PFN = BOOL(WINAPI *)(HANDLE);
        auto fn = reinterpret_cast<PFN>(
            reinterpret_cast<void *>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetProcessDpiAwarenessContext")));
        if (fn)
            fn(reinterpret_cast<HANDLE>(-4));
        else
            SetProcessDPIAware();
    }

    g_localName = GetLocalComputerNameW();
    g_configPath = GetExeDir() + L"\\peer.cfg";

    // Parse CLI overrides
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::wstring cliPeerIp;
    std::wstring cliHotkey;
    if (argv)
    {
        for (int i = 1; i < argc; ++i)
        {
            std::wstring arg = argv[i];
            if (arg.find(L"--config=") == 0)
                g_configPath = arg.substr(9);
            else if (arg.find(L"--peer=") == 0)
                cliPeerIp = arg.substr(7);
            else if (arg.find(L"--hotkey=") == 0)
                cliHotkey = arg.substr(9);
            else if (arg[0] != L'-' && cliPeerIp.empty())
                cliPeerIp = arg;
        }
        LocalFree(argv);
    }

    LoadConfigFile();
    if (!cliPeerIp.empty())
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        g_peerHostW = cliPeerIp;
        g_peerHostA = WideToUtf8(cliPeerIp);
    }
    if (!cliHotkey.empty())
    {
        std::lock_guard<std::mutex> lock(g_cfgMutex);
        ParseHotkey(cliHotkey, g_hotkey);
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0)
    {
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    // Bind bidirectional UDP socket on port 7777
    SOCKET udpSock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (udpSock == INVALID_SOCKET)
    {
        WSACleanup();
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    // Prevent Windows ICMP Port Unreachable from killing recvfrom() when peer is offline
    BOOL bNewBehavior = FALSE;
    DWORD dwBytesReturned = 0;
    WSAIoctl(udpSock, SIO_UDP_CONNRESET, &bNewBehavior, sizeof(bNewBehavior),
             nullptr, 0, &dwBytesReturned, nullptr, nullptr);

    DWORD rcvTimeout = 500;
    setsockopt(udpSock, SOL_SOCKET, SO_RCVTIMEO, reinterpret_cast<const char *>(&rcvTimeout), sizeof(rcvTimeout));

    int optReuse = 1;
    setsockopt(udpSock, SOL_SOCKET, SO_REUSEADDR, reinterpret_cast<const char *>(&optReuse), sizeof(optReuse));

    sockaddr_in localAddr{};
    localAddr.sin_family = AF_INET;
    localAddr.sin_addr.s_addr = INADDR_ANY;
    localAddr.sin_port = htons(static_cast<uint16_t>(g_udpPort));

    if (bind(udpSock, reinterpret_cast<sockaddr *>(&localAddr), sizeof(localAddr)) == SOCKET_ERROR)
    {
        closesocket(udpSock);
        WSACleanup();
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    {
        std::lock_guard<std::mutex> lock(g_netMutex);
        g_udpSock = udpSock;
    }

    ResolvePeerAddress();

    // Create 4 status dot icons in memory
    g_iconOffline = CreateStatusDotIcon(RGB(140, 140, 140), RGB(40, 40, 40));
    g_iconOnline = CreateStatusDotIcon(RGB(34, 197, 94), RGB(20, 83, 45));
    g_iconControlling = CreateStatusDotIcon(RGB(249, 115, 22), RGB(124, 45, 18));
    g_iconControlled = CreateStatusDotIcon(RGB(59, 130, 246), RGB(30, 58, 138));

    g_wmTaskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(WNDCLASSEXW);
    wc.lpfnWndProc = HiddenWndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"KMPeerHiddenWnd";
    if (!RegisterClassExW(&wc))
    {
        closesocket(udpSock);
        WSACleanup();
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    // Use a real invisible top-level window (not HWND_MESSAGE) so it receives
    // TaskbarCreated, WM_POWERBROADCAST, WM_ENDSESSION, and Tray messages properly.
    g_msgWnd = CreateWindowExW(0, wc.lpszClassName, L"KM Peer", WS_OVERLAPPED,
                               0, 0, 0, 0, nullptr, nullptr, hInst, nullptr);
    if (!g_msgWnd)
    {
        closesocket(udpSock);
        WSACleanup();
        if (hMutex) CloseHandle(hMutex);
        return 1;
    }

    RegisterCurrentHotkey();
    AddOrUpdateTrayIcon(true);

    HANDLE hCursorThread = CreateThread(nullptr, 0, CursorThreadProc, nullptr, 0, nullptr);
    std::thread clipThread(ClipboardServerThread);
    std::thread udpThread(UdpReceiverThread);
    std::thread hbThread(HeartbeatThread);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0)
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Graceful shutdown
    g_running.store(false, std::memory_order_release);

    {
        std::lock_guard<std::mutex> lock(g_netMutex);
        if (g_udpSock != INVALID_SOCKET)
        {
            closesocket(g_udpSock);
            g_udpSock = INVALID_SOCKET;
        }
    }
    if (g_clipListenSock != INVALID_SOCKET)
    {
        closesocket(g_clipListenSock);
        g_clipListenSock = INVALID_SOCKET;
    }
    if (g_cursorThreadId != 0)
        PostThreadMessageW(g_cursorThreadId, WM_QUIT, 0, 0);

    if (hbThread.joinable()) hbThread.join();
    if (udpThread.joinable()) udpThread.join();
    if (clipThread.joinable()) clipThread.join();
    if (hCursorThread)
    {
        WaitForSingleObject(hCursorThread, 1000);
        CloseHandle(hCursorThread);
    }

    DestroyIcon(g_iconOffline);
    DestroyIcon(g_iconOnline);
    DestroyIcon(g_iconControlling);
    DestroyIcon(g_iconControlled);

    WSACleanup();
    if (hMutex)
        CloseHandle(hMutex);
    return 0;
}

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <iostream>
#include <vector>
#include <atomic>
#include <algorithm>
#include <cmath>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "avrt.lib")

constexpr int AUDIO_PORT = 7779;

#pragma pack(push, 1)
struct AudioHeader {
    uint32_t magic;       // 0x4155444F ("AUDO")
    uint32_t seq;
    uint32_t sample_rate; // e.g. 44100 or 48000
    uint8_t  channels;    // 2
    uint8_t  bits;        // 16
    uint16_t data_len;    // bytes of PCM data
};
#pragma pack(pop)

static std::atomic<bool> g_running{true};
static float g_volumeGain = 0.85f; // Headroom to prevent digital clipping / overdrive

static BOOL WINAPI ConsoleHandler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_CLOSE_EVENT) {
        g_running.store(false);
        return TRUE;
    }
    return FALSE;
}

// Thread-safe lock-free Ring Buffer for smooth audio playback
class AudioRingBuffer {
public:
    AudioRingBuffer(size_t capacityBytes = 256 * 1024)
        : m_buffer(capacityBytes), m_capacity(capacityBytes), m_head(0), m_tail(0) {}

    size_t Write(const uint8_t *data, size_t bytes) {
        size_t head = m_head.load(std::memory_order_relaxed);
        size_t tail = m_tail.load(std::memory_order_acquire);
        size_t available = (tail > head) ? (tail - head - 1) : (m_capacity - head + tail - 1);

        if (bytes > available) bytes = available;
        if (bytes == 0) return 0;

        size_t firstPart = std::min(bytes, m_capacity - head);
        memcpy(&m_buffer[head], data, firstPart);
        if (bytes > firstPart) {
            memcpy(&m_buffer[0], data + firstPart, bytes - firstPart);
        }

        m_head.store((head + bytes) % m_capacity, std::memory_order_release);
        return bytes;
    }

    size_t Read(uint8_t *outData, size_t bytes) {
        size_t tail = m_tail.load(std::memory_order_relaxed);
        size_t head = m_head.load(std::memory_order_acquire);
        size_t available = (head >= tail) ? (head - tail) : (m_capacity - tail + head);

        size_t toRead = std::min(bytes, available);
        if (toRead == 0) {
            memset(outData, 0, bytes);
            return 0;
        }

        size_t firstPart = std::min(toRead, m_capacity - tail);
        memcpy(outData, &m_buffer[tail], firstPart);
        if (toRead > firstPart) {
            memcpy(outData + firstPart, &m_buffer[0], toRead - firstPart);
        }

        if (toRead < bytes) {
            memset(outData + toRead, 0, bytes - toRead);
        }

        m_tail.store((tail + toRead) % m_capacity, std::memory_order_release);
        return toRead;
    }

    size_t GetBufferedBytes() const {
        size_t head = m_head.load(std::memory_order_relaxed);
        size_t tail = m_tail.load(std::memory_order_relaxed);
        return (head >= tail) ? (head - tail) : (m_capacity - tail + head);
    }

private:
    std::vector<uint8_t> m_buffer;
    size_t m_capacity;
    std::atomic<size_t> m_head;
    std::atomic<size_t> m_tail;
};

static AudioRingBuffer g_ringBuffer(512 * 1024);

int wmain(int argc, wchar_t *argv[]) {
    SetConsoleCtrlHandler(ConsoleHandler, TRUE);

    // Optional volume argument: audio_receiver.exe --volume=80
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg.find(L"--volume=") == 0) {
            int vol = _wtoi(arg.substr(9).c_str());
            if (vol > 0 && vol <= 100) {
                g_volumeGain = vol / 100.0f;
            }
        }
    }

    WSADATA wsa{};
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        std::wcerr << L"[!] WSAStartup failed\n";
        return 1;
    }

    SOCKET sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock == INVALID_SOCKET) {
        std::wcerr << L"[!] socket() failed\n";
        WSACleanup();
        return 1;
    }

    int rcvbuf = 1024 * 1024; // 1 MB UDP receive buffer
    setsockopt(sock, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<const char*>(&rcvbuf), sizeof(rcvbuf));

    sockaddr_in localAddr{};
    localAddr.sin_family = AF_INET;
    localAddr.sin_port = htons(AUDIO_PORT);
    localAddr.sin_addr.s_addr = INADDR_ANY;

    if (bind(sock, reinterpret_cast<sockaddr*>(&localAddr), sizeof(localAddr)) == SOCKET_ERROR) {
        std::wcerr << L"[!] bind() failed on UDP port " << AUDIO_PORT << L"\n";
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::wcerr << L"[!] CoInitializeEx failed\n";
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    std::wcout << L"[*] KM Audio Receiver: Initializing high-definition output on UDP " << AUDIO_PORT << L"...\n";

    IMMDeviceEnumerator *pEnumerator = nullptr;
    hr = CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL,
                          __uuidof(IMMDeviceEnumerator), reinterpret_cast<void**>(&pEnumerator));
    if (FAILED(hr)) {
        std::wcerr << L"[!] CoCreateInstance MMDeviceEnumerator failed\n";
        CoUninitialize();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    IMMDevice *pDevice = nullptr;
    hr = pEnumerator->GetDefaultAudioEndpoint(eRender, eConsole, &pDevice);
    if (FAILED(hr)) {
        std::wcerr << L"[!] GetDefaultAudioEndpoint failed\n";
        pEnumerator->Release();
        CoUninitialize();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    IAudioClient *pAudioClient = nullptr;
    hr = pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&pAudioClient));
    if (FAILED(hr)) {
        std::wcerr << L"[!] Activate IAudioClient failed\n";
        pDevice->Release();
        pEnumerator->Release();
        CoUninitialize();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    // Default 48kHz Stereo 16-bit PCM
    WAVEFORMATEX wfx{};
    wfx.wFormatTag = WAVE_FORMAT_PCM;
    wfx.nChannels = 2;
    wfx.nSamplesPerSec = 48000;
    wfx.wBitsPerSample = 16;
    wfx.nBlockAlign = (wfx.nChannels * wfx.wBitsPerSample) / 8;
    wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;
    wfx.cbSize = 0;

    constexpr REFERENCE_TIME REFTIMES_PER_SEC = 10000000;
    constexpr REFERENCE_TIME hnsBufferDuration = REFTIMES_PER_SEC / 10; // 100ms hardware buffer

    hr = pAudioClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_EVENTCALLBACK,
        hnsBufferDuration,
        0,
        &wfx,
        nullptr
    );

    HANDLE hAudioEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (SUCCEEDED(hr)) {
        pAudioClient->SetEventHandle(hAudioEvent);
    } else {
        // Fallback without EventCallback
        pAudioClient->Release();
        pDevice->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&pAudioClient));
        pAudioClient->Initialize(AUDCLNT_SHAREMODE_SHARED, 0, hnsBufferDuration, 0, &wfx, nullptr);
        CloseHandle(hAudioEvent);
        hAudioEvent = nullptr;
    }

    IAudioRenderClient *pRenderClient = nullptr;
    hr = pAudioClient->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&pRenderClient));
    if (FAILED(hr)) {
        std::wcerr << L"[!] GetService IAudioRenderClient failed\n";
        pAudioClient->Release();
        pDevice->Release();
        pEnumerator->Release();
        CoUninitialize();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    UINT32 bufferFrameCount = 0;
    pAudioClient->GetBufferSize(&bufferFrameCount);
    pAudioClient->Start();

    std::wcout << L"[v] Clean Audio Engine started (Headroom Gain: " << static_cast<int>(g_volumeGain * 100) << L"%).\n";

    // Playback worker thread: consumes from jitter ring buffer into sound card
    HANDLE hRenderThread = CreateThread(nullptr, 0, [](LPVOID param) -> DWORD {
        auto *params = reinterpret_cast<void**>(param);
        auto *audioClient = reinterpret_cast<IAudioClient*>(params[0]);
        auto *renderClient = reinterpret_cast<IAudioRenderClient*>(params[1]);
        HANDLE audioEvent = reinterpret_cast<HANDLE>(params[2]);
        UINT32 bufFrames = *reinterpret_cast<UINT32*>(params[3]);

        std::vector<int16_t> renderPcm(bufFrames * 2);

        while (g_running.load(std::memory_order_relaxed)) {
            if (audioEvent) {
                WaitForSingleObject(audioEvent, 20);
            } else {
                Sleep(5);
            }

            UINT32 numPaddingFrames = 0;
            if (FAILED(audioClient->GetCurrentPadding(&numPaddingFrames))) continue;

            UINT32 numFramesAvailable = bufFrames - numPaddingFrames;
            if (numFramesAvailable == 0) continue;

            size_t bytesNeeded = numFramesAvailable * 4; // 2 channels * 2 bytes
            if (renderPcm.size() * sizeof(int16_t) < bytesNeeded) {
                renderPcm.resize(bytesNeeded / sizeof(int16_t));
            }

            g_ringBuffer.Read(reinterpret_cast<uint8_t*>(renderPcm.data()), bytesNeeded);

            // Apply soft volume headroom to prevent overdrive / clipping
            for (size_t i = 0; i < bytesNeeded / sizeof(int16_t); ++i) {
                float sample = renderPcm[i] * g_volumeGain;
                if (sample > 32767.0f) sample = 32767.0f;
                if (sample < -32768.0f) sample = -32768.0f;
                renderPcm[i] = static_cast<int16_t>(sample);
            }

            BYTE *pBuffer = nullptr;
            if (SUCCEEDED(renderClient->GetBuffer(numFramesAvailable, &pBuffer))) {
                memcpy(pBuffer, renderPcm.data(), bytesNeeded);
                renderClient->ReleaseBuffer(numFramesAvailable, 0);
            }
        }
        return 0;
    }, new void*[4]{pAudioClient, pRenderClient, hAudioEvent, &bufferFrameCount}, 0, nullptr);

    // Main thread: receives UDP packets and pushes into ring buffer
    std::vector<uint8_t> recvBuf(65536);
    sockaddr_in fromAddr{};
    int fromLen = sizeof(fromAddr);

    while (g_running.load(std::memory_order_relaxed)) {
        int bytesReceived = recvfrom(sock, reinterpret_cast<char*>(recvBuf.data()),
                                     static_cast<int>(recvBuf.size()), 0,
                                     reinterpret_cast<sockaddr*>(&fromAddr), &fromLen);

        if (bytesReceived <= static_cast<int>(sizeof(AudioHeader))) {
            continue;
        }

        const AudioHeader *hdr = reinterpret_cast<const AudioHeader*>(recvBuf.data());
        if (hdr->magic != 0x4155444F || hdr->data_len == 0) {
            continue;
        }

        const uint8_t *pcmData = recvBuf.data() + sizeof(AudioHeader);
        g_ringBuffer.Write(pcmData, hdr->data_len);
    }

    WaitForSingleObject(hRenderThread, 1000);
    CloseHandle(hRenderThread);
    if (hAudioEvent) CloseHandle(hAudioEvent);

    pAudioClient->Stop();
    pRenderClient->Release();
    pAudioClient->Release();
    pDevice->Release();
    pEnumerator->Release();
    CoUninitialize();
    closesocket(sock);
    WSACleanup();

    std::wcout << L"[*] Audio receiver stopped.\n";
    return 0;
}

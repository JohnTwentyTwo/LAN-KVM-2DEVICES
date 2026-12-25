#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <mmdeviceapi.h>
#include <audioclient.h>
#include <iostream>
#include <vector>
#include <atomic>
#include <string>
#include <cmath>
#include <algorithm>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "ole32.lib")

constexpr int AUDIO_PORT = 7779;
constexpr uint32_t TARGET_SAMPLE_RATE = 48000;

#pragma pack(push, 1)
struct AudioHeader {
    uint32_t magic;       // 0x4155444F ("AUDO")
    uint32_t seq;
    uint32_t sample_rate; // 48000
    uint8_t  channels;    // 2
    uint8_t  bits;        // 16
    uint16_t data_len;
};
#pragma pack(pop)

static std::atomic<bool> g_running{true};

static BOOL WINAPI ConsoleHandler(DWORD signal) {
    if (signal == CTRL_C_EVENT || signal == CTRL_CLOSE_EVENT) {
        g_running.store(false);
        return TRUE;
    }
    return FALSE;
}

int wmain(int argc, wchar_t *argv[]) {
    SetConsoleCtrlHandler(ConsoleHandler, TRUE);

    std::wstring targetIp;
    if (argc >= 2 && argv[1][0] != L'-') {
        targetIp = argv[1];
    } else {
        std::wcerr << L"Usage: audio_sender.exe <receiver_ip>\n";
        return 1;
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

    // Tang buffer gui UDP
    int sndbuf = 512 * 1024;
    setsockopt(sock, SOL_SOCKET, SO_SNDBUF, reinterpret_cast<const char*>(&sndbuf), sizeof(sndbuf));

    sockaddr_in targetAddr{};
    targetAddr.sin_family = AF_INET;
    targetAddr.sin_port = htons(AUDIO_PORT);
    char hostA[256]{};
    WideCharToMultiByte(CP_UTF8, 0, targetIp.c_str(), -1, hostA, sizeof(hostA), nullptr, nullptr);
    inet_pton(AF_INET, hostA, &targetAddr.sin_addr);

    HRESULT hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(hr)) {
        std::wcerr << L"[!] CoInitializeEx failed\n";
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    std::wcout << L"[*] KM Audio Sender: Streaming audio to " << targetIp << L":" << AUDIO_PORT << L"...\n";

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
        std::wcerr << L"[!] GetDefaultAudioEndpoint failed (No default speaker found)\n";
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

    WAVEFORMATEX *pwfx = nullptr;
    hr = pAudioClient->GetMixFormat(&pwfx);
    if (FAILED(hr)) {
        std::wcerr << L"[!] GetMixFormat failed\n";
        pAudioClient->Release();
        pDevice->Release();
        pEnumerator->Release();
        CoUninitialize();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    constexpr REFERENCE_TIME REFTIMES_PER_SEC = 10000000;
    constexpr REFERENCE_TIME hnsBufferDuration = REFTIMES_PER_SEC / 20; // 50ms buffer

    hr = pAudioClient->Initialize(
        AUDCLNT_SHAREMODE_SHARED,
        AUDCLNT_STREAMFLAGS_LOOPBACK,
        hnsBufferDuration,
        0,
        pwfx,
        nullptr
    );

    if (FAILED(hr)) {
        std::wcerr << L"[!] IAudioClient::Initialize Loopback failed\n";
        CoTaskMemFree(pwfx);
        pAudioClient->Release();
        pDevice->Release();
        pEnumerator->Release();
        CoUninitialize();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    IAudioCaptureClient *pCaptureClient = nullptr;
    hr = pAudioClient->GetService(__uuidof(IAudioCaptureClient), reinterpret_cast<void**>(&pCaptureClient));
    if (FAILED(hr)) {
        std::wcerr << L"[!] GetService IAudioCaptureClient failed\n";
        CoTaskMemFree(pwfx);
        pAudioClient->Release();
        pDevice->Release();
        pEnumerator->Release();
        CoUninitialize();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    hr = pAudioClient->Start();
    if (FAILED(hr)) {
        std::wcerr << L"[!] IAudioClient::Start failed\n";
        pCaptureClient->Release();
        CoTaskMemFree(pwfx);
        pAudioClient->Release();
        pDevice->Release();
        pEnumerator->Release();
        CoUninitialize();
        closesocket(sock);
        WSACleanup();
        return 1;
    }

    std::wcout << L"[v] WASAPI Loopback active: " << pwfx->nSamplesPerSec << L" Hz, "
               << pwfx->nChannels << L" channels, " << pwfx->wBitsPerSample << L" bits\n";

    uint32_t seq = 0;
    std::vector<int16_t> pcm16Buffer;
    std::vector<int16_t> resampledPcm;
    std::vector<uint8_t> sendPacket;

    double resampleRatio = static_cast<double>(TARGET_SAMPLE_RATE) / static_cast<double>(pwfx->nSamplesPerSec);

    while (g_running.load(std::memory_order_relaxed)) {
        UINT32 nextPacketSize = 0;
        hr = pCaptureClient->GetNextPacketSize(&nextPacketSize);
        if (FAILED(hr)) break;

        if (nextPacketSize == 0) {
            Sleep(3);
            continue;
        }

        BYTE *pData = nullptr;
        UINT32 numFramesAvailable = 0;
        DWORD flags = 0;

        hr = pCaptureClient->GetBuffer(&pData, &numFramesAvailable, &flags, nullptr, nullptr);
        if (FAILED(hr)) {
            Sleep(3);
            continue;
        }

        if (numFramesAvailable > 0) {
            pcm16Buffer.resize(numFramesAvailable * 2);

            if (flags & AUDCLNT_BUFFERFLAGS_SILENT) {
                memset(pcm16Buffer.data(), 0, pcm16Buffer.size() * sizeof(int16_t));
            } else {
                bool isFloat = (pwfx->wFormatTag == WAVE_FORMAT_IEEE_FLOAT ||
                               (pwfx->wFormatTag == WAVE_FORMAT_EXTENSIBLE &&
                                reinterpret_cast<WAVEFORMATEXTENSIBLE*>(pwfx)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT));

                if (isFloat) {
                    const float *src = reinterpret_cast<const float*>(pData);
                    for (UINT32 f = 0; f < numFramesAvailable; ++f) {
                        float left = src[f * pwfx->nChannels];
                        float right = (pwfx->nChannels > 1) ? src[f * pwfx->nChannels + 1] : left;

                        // Soft limiting / headroom (0.85x) to eliminate distortion & digital overdrive
                        left *= 0.85f;
                        right *= 0.85f;
                        if (left > 1.0f) left = 1.0f;
                        if (left < -1.0f) left = -1.0f;
                        if (right > 1.0f) right = 1.0f;
                        if (right < -1.0f) right = -1.0f;

                        pcm16Buffer[f * 2] = static_cast<int16_t>(left * 32767.0f);
                        pcm16Buffer[f * 2 + 1] = static_cast<int16_t>(right * 32767.0f);
                    }
                } else if (pwfx->wBitsPerSample == 16) {
                    const int16_t *src16 = reinterpret_cast<const int16_t*>(pData);
                    for (UINT32 f = 0; f < numFramesAvailable; ++f) {
                        int32_t left = static_cast<int32_t>(src16[f * pwfx->nChannels] * 0.85f);
                        int32_t right = (pwfx->nChannels > 1) ? static_cast<int32_t>(src16[f * pwfx->nChannels + 1] * 0.85f) : left;
                        pcm16Buffer[f * 2] = static_cast<int16_t>(left);
                        pcm16Buffer[f * 2 + 1] = static_cast<int16_t>(right);
                    }
                }
            }

            // Resample to exact 48000 Hz if needed
            const int16_t *finalPcm = pcm16Buffer.data();
            size_t finalFrames = numFramesAvailable;

            if (pwfx->nSamplesPerSec != TARGET_SAMPLE_RATE) {
                size_t outFrames = static_cast<size_t>(numFramesAvailable * resampleRatio + 0.5);
                resampledPcm.resize(outFrames * 2);

                for (size_t i = 0; i < outFrames; ++i) {
                    double srcIdx = i / resampleRatio;
                    size_t idx0 = static_cast<size_t>(srcIdx);
                    size_t idx1 = std::min(idx0 + 1, static_cast<size_t>(numFramesAvailable - 1));
                    double frac = srcIdx - idx0;

                    resampledPcm[i * 2] = static_cast<int16_t>(pcm16Buffer[idx0 * 2] * (1.0 - frac) + pcm16Buffer[idx1 * 2] * frac);
                    resampledPcm[i * 2 + 1] = static_cast<int16_t>(pcm16Buffer[idx0 * 2 + 1] * (1.0 - frac) + pcm16Buffer[idx1 * 2 + 1] * frac);
                }
                finalPcm = resampledPcm.data();
                finalFrames = outFrames;
            }

            size_t pcmBytes = finalFrames * 4; // 2 channels * 2 bytes
            sendPacket.resize(sizeof(AudioHeader) + pcmBytes);

            AudioHeader *hdr = reinterpret_cast<AudioHeader*>(sendPacket.data());
            hdr->magic = 0x4155444F;
            hdr->seq = seq++;
            hdr->sample_rate = TARGET_SAMPLE_RATE;
            hdr->channels = 2;
            hdr->bits = 16;
            hdr->data_len = static_cast<uint16_t>(pcmBytes);

            memcpy(sendPacket.data() + sizeof(AudioHeader), finalPcm, pcmBytes);

            sendto(sock, reinterpret_cast<const char*>(sendPacket.data()),
                   static_cast<int>(sendPacket.size()), 0,
                   reinterpret_cast<const sockaddr*>(&targetAddr), sizeof(targetAddr));
        }

        pCaptureClient->ReleaseBuffer(numFramesAvailable);
    }

    pAudioClient->Stop();
    pCaptureClient->Release();
    CoTaskMemFree(pwfx);
    pAudioClient->Release();
    pDevice->Release();
    pEnumerator->Release();
    CoUninitialize();
    closesocket(sock);
    WSACleanup();

    std::wcout << L"[*] Audio streaming stopped.\n";
    return 0;
}

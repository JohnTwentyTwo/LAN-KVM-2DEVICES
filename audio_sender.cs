using System;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Threading;

namespace KMAudio
{
    class Program
    {
        private const int AUDIO_PORT = 7779;
        private const uint AUDCLNT_STREAMFLAGS_LOOPBACK = 0x00020000;
        private const uint AUDCLNT_SHAREMODE_SHARED = 0;
        private const uint AUDCLNT_BUFFERFLAGS_SILENT = 0x2;

        [Guid("BCDE0395-E52F-467C-8E3D-C4579291692E")]
        [ComImport]
        private class MMDeviceEnumeratorComObject { }

        [Guid("A95664D2-9614-4F35-A746-DE8DB63617E6")]
        [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        [ComImport]
        private interface IMMDeviceEnumerator
        {
            [PreserveSig]
            int EnumAudioEndpoints(int dataFlow, int stateMask, out IntPtr ppDevices);
            [PreserveSig]
            int GetDefaultAudioEndpoint(int dataFlow, int role, out IMMDevice ppDevice);
            [PreserveSig]
            int GetDevice(string pwstrId, out IMMDevice ppDevice);
            [PreserveSig]
            int RegisterEndpointNotificationCallback(IntPtr pClient);
            [PreserveSig]
            int UnregisterEndpointNotificationCallback(IntPtr pClient);
        }

        [Guid("D666063F-1587-4E43-81F1-B948E807363F")]
        [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        [ComImport]
        private interface IMMDevice
        {
            [PreserveSig]
            int Activate(ref Guid iid, uint dwClsCtx, IntPtr pActivationParams, [MarshalAs(UnmanagedType.IUnknown)] out object ppInterface);
            [PreserveSig]
            int OpenPropertyStore(int stgmAccess, out IntPtr ppProperties);
            [PreserveSig]
            int GetId([MarshalAs(UnmanagedType.LPWStr)] out string ppstrId);
            [PreserveSig]
            int GetState(out int pdwState);
        }

        [Guid("1CB9A478-7868-469C-B01A-02F4F212865B")]
        [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        [ComImport]
        private interface IAudioClient
        {
            [PreserveSig]
            int Initialize(uint ShareMode, uint StreamFlags, long hnsBufferDuration, long hnsPeriodicity, [In] IntPtr pFormat, [In] IntPtr AudioSessionGuid);
            [PreserveSig]
            int GetBufferSize(out uint pNumBufferFrames);
            [PreserveSig]
            int GetStreamLatency(out long phnsLatency);
            [PreserveSig]
            int GetCurrentPadding(out uint pNumPaddingFrames);
            [PreserveSig]
            int IsFormatSupported(uint ShareMode, [In] IntPtr pFormat, out IntPtr ppClosestMatch);
            [PreserveSig]
            int GetMixFormat(out IntPtr ppDeviceFormat);
            [PreserveSig]
            int GetDevicePeriod(out long phnsDefaultDevicePeriod, out long phnsMinimumDevicePeriod);
            [PreserveSig]
            int Start();
            [PreserveSig]
            int Stop();
            [PreserveSig]
            int Reset();
            [PreserveSig]
            int SetEventHandle(IntPtr eventHandle);
            [PreserveSig]
            int GetService(ref Guid riid, [MarshalAs(UnmanagedType.IUnknown)] out object ppv);
        }

        [Guid("C8ADBD64-E71E-48A0-A4DE-185C395CD317")]
        [InterfaceType(ComInterfaceType.InterfaceIsIUnknown)]
        [ComImport]
        private interface IAudioCaptureClient
        {
            [PreserveSig]
            int GetBuffer(out IntPtr ppData, out uint pNumFramesToRead, out uint pdwFlags, out ulong pu64DevicePosition, out ulong pu64QPCPosition);
            [PreserveSig]
            int ReleaseBuffer(uint NumFramesRead);
            [PreserveSig]
            int GetNextPacketSize(out uint pNumFramesInNextPacket);
        }

        [StructLayout(LayoutKind.Sequential)]
        private struct WAVEFORMATEX
        {
            public ushort wFormatTag;
            public ushort nChannels;
            public uint nSamplesPerSec;
            public uint nAvgBytesPerSec;
            public ushort nBlockAlign;
            public ushort wBitsPerSample;
            public ushort cbSize;
        }

        static void Main(string[] args)
        {
            string targetIp = "127.0.0.1";
            if (args.Length > 0 && !string.IsNullOrWhiteSpace(args[0]))
            {
                targetIp = args[0].Trim();
            }
            else
            {
                try
                {
                    if (File.Exists("sender.cfg"))
                    {
                        foreach (var line in File.ReadAllLines("sender.cfg"))
                        {
                            if (line.StartsWith("DEFAULT_IP=") || line.StartsWith("TARGET_IP="))
                            {
                                string val = line.Substring(line.IndexOf('=') + 1).Trim();
                                if (!string.IsNullOrEmpty(val)) targetIp = val;
                            }
                        }
                    }
                }
                catch { }
            }

            Console.WriteLine("[*] KM Audio Sender (Laptop -> PC)");
            Console.WriteLine("[*] Streaming laptop system audio to: {0}:{1}", targetIp, AUDIO_PORT);

            UdpClient udp = new UdpClient();
            IPEndPoint endPoint = new IPEndPoint(IPAddress.Parse(targetIp), AUDIO_PORT);

            try
            {
                var enumerator = (IMMDeviceEnumerator)new MMDeviceEnumeratorComObject();
                IMMDevice device;
                int hr = enumerator.GetDefaultAudioEndpoint(0, 0, out device); // eRender = 0, eConsole = 0
                if (hr < 0 || device == null)
                {
                    Console.WriteLine("[!] GetDefaultAudioEndpoint failed: 0x{0:X}", hr);
                    return;
                }

                Guid iidAudioClient = new Guid("1CB9A478-7868-469C-B01A-02F4F212865B");
                object audioClientObj;
                hr = device.Activate(ref iidAudioClient, 1, IntPtr.Zero, out audioClientObj);
                if (hr < 0 || audioClientObj == null)
                {
                    Console.WriteLine("[!] Device Activate IAudioClient failed: 0x{0:X}", hr);
                    return;
                }

                var audioClient = (IAudioClient)audioClientObj;

                IntPtr pMixFormat;
                hr = audioClient.GetMixFormat(out pMixFormat);
                if (hr < 0 || pMixFormat == IntPtr.Zero)
                {
                    Console.WriteLine("[!] GetMixFormat failed: 0x{0:X}", hr);
                    return;
                }

                var wfx = (WAVEFORMATEX)Marshal.PtrToStructure(pMixFormat, typeof(WAVEFORMATEX));

                long hnsBufferDuration = 10000000 / 20; // 50ms buffer
                hr = audioClient.Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK, hnsBufferDuration, 0, pMixFormat, IntPtr.Zero);
                if (hr < 0)
                {
                    Console.WriteLine("[!] IAudioClient.Initialize failed: 0x{0:X}", hr);
                    return;
                }

                Guid iidCaptureClient = new Guid("C8ADBD64-E71E-48A0-A4DE-185C395CD317");
                object captureClientObj;
                hr = audioClient.GetService(ref iidCaptureClient, out captureClientObj);
                if (hr < 0 || captureClientObj == null)
                {
                    Console.WriteLine("[!] GetService IAudioCaptureClient failed: 0x{0:X}", hr);
                    return;
                }

                var captureClient = (IAudioCaptureClient)captureClientObj;

                hr = audioClient.Start();
                if (hr < 0)
                {
                    Console.WriteLine("[!] IAudioClient.Start failed: 0x{0:X}", hr);
                    return;
                }

                Console.WriteLine("[v] WASAPI Loopback capture started ({0} Hz, {1} ch, {2} bits)", wfx.nSamplesPerSec, wfx.nChannels, wfx.wBitsPerSample);

                uint seq = 0;
                byte[] packetBuf = new byte[65536];

                while (true)
                {
                    uint nextPacketSize;
                    captureClient.GetNextPacketSize(out nextPacketSize);
                    if (nextPacketSize == 0)
                    {
                        Thread.Sleep(5);
                        continue;
                    }

                    IntPtr pData;
                    uint numFramesToRead;
                    uint flags;
                    ulong pos1, pos2;

                    if (captureClient.GetBuffer(out pData, out numFramesToRead, out flags, out pos1, out pos2) == 0)
                    {
                        if (numFramesToRead > 0)
                        {
                            int sampleCount = (int)(numFramesToRead * wfx.nChannels);
                            int pcmBytes = sampleCount * 2; // 16-bit PCM

                            // Header (16 bytes)
                            BitConverter.GetBytes(0x4155444F).CopyTo(packetBuf, 0);
                            BitConverter.GetBytes(seq++).CopyTo(packetBuf, 4);
                            BitConverter.GetBytes(wfx.nSamplesPerSec).CopyTo(packetBuf, 8);
                            packetBuf[12] = (byte)wfx.nChannels;
                            packetBuf[13] = 16; // 16-bit
                            BitConverter.GetBytes((ushort)pcmBytes).CopyTo(packetBuf, 14);

                            if ((flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0)
                            {
                                Array.Clear(packetBuf, 16, pcmBytes);
                            }
                            else
                            {
                                if (wfx.wBitsPerSample == 32)
                                {
                                    // Float32 to Int16 PCM conversion
                                    unsafe
                                    {
                                        float* fSrc = (float*)pData.ToPointer();
                                        fixed (byte* pDstBytes = &packetBuf[16])
                                        {
                                            short* sDst = (short*)pDstBytes;
                                            for (int i = 0; i < sampleCount; i++)
                                            {
                                                float val = fSrc[i];
                                                if (val > 1.0f) val = 1.0f;
                                                if (val < -1.0f) val = -1.0f;
                                                sDst[i] = (short)(val * 32767.0f);
                                            }
                                        }
                                    }
                                }
                                else if (wfx.wBitsPerSample == 16)
                                {
                                    Marshal.Copy(pData, packetBuf, 16, pcmBytes);
                                }
                            }

                            udp.Send(packetBuf, 16 + pcmBytes, endPoint);
                        }

                        captureClient.ReleaseBuffer(numFramesToRead);
                    }
                }
            }
            catch (Exception ex)
            {
                Console.WriteLine("[!] Error: {0}", ex.Message);
            }
        }
    }
}

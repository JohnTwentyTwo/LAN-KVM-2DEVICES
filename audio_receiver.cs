using System;
using System.Net;
using System.Net.Sockets;
using System.Runtime.InteropServices;
using System.Threading;

namespace KMAudio
{
    class ReceiverProgram
    {
        private const int AUDIO_PORT = 7779;
        private const int NUM_BUFFERS = 16;
        private const int BUFFER_SIZE = 4096;

        [StructLayout(LayoutKind.Sequential)]
        public struct WAVEFORMATEX
        {
            public ushort wFormatTag;
            public ushort nChannels;
            public uint nSamplesPerSec;
            public uint nAvgBytesPerSec;
            public ushort nBlockAlign;
            public ushort wBitsPerSample;
            public ushort cbSize;
        }

        [StructLayout(LayoutKind.Sequential)]
        public struct WAVEHDR
        {
            public IntPtr lpData;
            public uint dwBufferLength;
            public uint dwBytesRecorded;
            public IntPtr dwUser;
            public uint dwFlags;
            public uint dwLoops;
            public IntPtr lpNext;
            public IntPtr reserved;
        }

        [DllImport("winmm.dll")]
        public static extern int waveOutOpen(out IntPtr hWaveOut, uint uDeviceID, ref WAVEFORMATEX lpFormat, IntPtr dwCallback, IntPtr dwInstance, uint fdwOpen);

        [DllImport("winmm.dll")]
        public static extern int waveOutPrepareHeader(IntPtr hWaveOut, ref WAVEHDR lpWaveHdr, uint uSize);

        [DllImport("winmm.dll")]
        public static extern int waveOutUnprepareHeader(IntPtr hWaveOut, ref WAVEHDR lpWaveHdr, uint uSize);

        [DllImport("winmm.dll")]
        public static extern int waveOutWrite(IntPtr hWaveOut, ref WAVEHDR lpWaveHdr, uint uSize);

        [DllImport("winmm.dll")]
        public static extern int waveOutClose(IntPtr hWaveOut);

        static void Main(string[] args)
        {
            Console.WriteLine("[*] KM Audio Receiver (PC Speaker / Headphone Output)");
            Console.WriteLine("[*] Listening for Laptop audio stream on UDP port {0}...", AUDIO_PORT);

            WAVEFORMATEX wfx = new WAVEFORMATEX
            {
                wFormatTag = 1, // PCM
                nChannels = 2,
                nSamplesPerSec = 48000,
                wBitsPerSample = 16,
                nBlockAlign = (ushort)(2 * 16 / 8),
                nAvgBytesPerSec = 48000 * 4,
                cbSize = 0
            };

            IntPtr hWaveOut;
            int rc = waveOutOpen(out hWaveOut, 0xFFFFFFFF, ref wfx, IntPtr.Zero, IntPtr.Zero, 0); // WAVE_MAPPER = -1
            if (rc != 0)
            {
                Console.WriteLine("[!] waveOutOpen failed with error code: {0}", rc);
                return;
            }

            Console.WriteLine("[v] Audio output device opened (48000 Hz, Stereo, 16-bit PCM).");

            UdpClient udp = new UdpClient(AUDIO_PORT);
            udp.Client.ReceiveBufferSize = 512 * 1024;
            IPEndPoint remoteEp = new IPEndPoint(IPAddress.Any, 0);

            // Ring buffers for waveOut
            IntPtr[] pBuffers = new IntPtr[NUM_BUFFERS];
            WAVEHDR[] headers = new WAVEHDR[NUM_BUFFERS];
            for (int i = 0; i < NUM_BUFFERS; i++)
            {
                pBuffers[i] = Marshal.AllocHGlobal(65536);
                headers[i] = new WAVEHDR
                {
                    lpData = pBuffers[i],
                    dwBufferLength = 0,
                    dwFlags = 0
                };
            }

            int bufIdx = 0;

            try
            {
                while (true)
                {
                    byte[] packet = udp.Receive(ref remoteEp);
                    if (packet.Length <= 16) continue;

                    uint magic = BitConverter.ToUInt32(packet, 0);
                    if (magic != 0x4155444F) continue; // "AUDO"

                    ushort dataLen = BitConverter.ToUInt16(packet, 14);
                    if (dataLen == 0 || dataLen > packet.Length - 16) continue;

                    // Copy PCM data to current waveOut buffer
                    Marshal.Copy(packet, 16, pBuffers[bufIdx], dataLen);

                    // Clean previous header if done
                    if ((headers[bufIdx].dwFlags & 0x00000001) != 0) // WHDR_DONE
                    {
                        waveOutUnprepareHeader(hWaveOut, ref headers[bufIdx], (uint)Marshal.SizeOf(typeof(WAVEHDR)));
                    }

                    headers[bufIdx].dwBufferLength = dataLen;
                    headers[bufIdx].dwFlags = 0;

                    waveOutPrepareHeader(hWaveOut, ref headers[bufIdx], (uint)Marshal.SizeOf(typeof(WAVEHDR)));
                    waveOutWrite(hWaveOut, ref headers[bufIdx], (uint)Marshal.SizeOf(typeof(WAVEHDR)));

                    bufIdx = (bufIdx + 1) % NUM_BUFFERS;
                }
            }
            catch (Exception ex)
            {
                Console.WriteLine("[!] Receiver error: {0}", ex.Message);
            }
            finally
            {
                waveOutClose(hWaveOut);
                for (int i = 0; i < NUM_BUFFERS; i++)
                {
                    Marshal.FreeHGlobal(pBuffers[i]);
                }
            }
        }
    }
}

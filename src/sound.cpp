// The sound is made here, so there is no file to install.

#include "sound.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <mmsystem.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>

#pragma comment(lib, "winmm.lib")

namespace sound {
namespace {

constexpr int kRate = 44100;
constexpr int kSamples = kRate * 32 / 100;

// A 16-bit mono WAV file in memory.
std::vector<uint8_t> MakeChime()
{
    struct Header {
        char riff[4] = {'R', 'I', 'F', 'F'};
        uint32_t size = 36 + kSamples * 2;
        char wave[8] = {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '};
        uint32_t formatSize = 16;
        uint16_t format = 1, channels = 1;
        uint32_t rate = kRate, bytesPerSecond = kRate * 2;
        uint16_t blockSize = 2, bits = 16;
        char data[4] = {'d', 'a', 't', 'a'};
        uint32_t dataSize = kSamples * 2;
    } header;
    static_assert(sizeof(Header) == 44, "a WAV header is 44 bytes");

    std::vector<uint8_t> wav(sizeof header + kSamples * 2);
    std::memcpy(wav.data(), &header, sizeof header);
    for (int i = 0; i < kSamples; i++) {
        const float t = static_cast<float>(i) / kRate;
        const bool second = t >= 0.22f;
        const float since = second ? t - 0.22f : t;
        const float fade = (since < 0.004f ? since / 0.004f : 1.0f) * std::exp(-since * 45.0f); // no click at the start
        const float pitch = second ? 1760.0f : 1320.0f;
        const auto sample = static_cast<int16_t>(9000.0f * fade * std::sin(6.2831853f * pitch * since));
        std::memcpy(wav.data() + sizeof header + i * 2, &sample, 2);
    }
    return wav;
}

} // namespace

void Flash()
{
    static const std::vector<uint8_t> chime = MakeChime();
    PlaySoundA(reinterpret_cast<const char*>(chime.data()), nullptr, SND_MEMORY | SND_ASYNC | SND_NODEFAULT);
}

void Stop() { PlaySoundA(nullptr, nullptr, 0); }

} // namespace sound

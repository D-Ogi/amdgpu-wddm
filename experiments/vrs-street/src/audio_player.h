/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#pragma once

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <mmsystem.h>
#include <cstdint>
#include <string>
#include <vector>

namespace nagi {

// Lightweight, zero-COM Win32 waveOut WAV player for Nagi Bench dance music.
// Fails soft if no audio device is present; supports seamless looping, pause/resume,
// mute/unmute, and sample-accurate playback clock for beat-locked choreography.
class AudioPlayer {
public:
    AudioPlayer() = default;
    ~AudioPlayer();

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    bool LoadWav(const std::string& path, std::string& outError);
    bool IsLoaded() const { return !m_pcm.empty() && m_sampleRate > 0 && m_blockAlign > 0; }

    uint32_t SampleRate() const { return m_sampleRate; }
    uint16_t Channels() const { return m_channels; }
    uint64_t TotalFrames() const { return m_totalFrames; }
    double   DurationSeconds() const {
        return (m_sampleRate > 0) ? ((double)m_totalFrames / (double)m_sampleRate) : 0.0;
    }

    // Opens the default Windows audio output device and begins playback.
    // Returns false with outError if no device is available (caller continues silently).
    bool Start(bool loop, std::string& outError);
    void Stop();

    void SetPaused(bool paused);
    void SetMuted(bool muted);
    bool IsPlaying() const { return m_playing; }
    bool IsPaused() const { return m_paused; }
    bool IsMuted() const { return m_muted; }

    // Returns current playback position in seconds (wrapped modulo DurationSeconds when looping),
    // or -1.0 if audio playback is not active.
    double GetPlaybackSeconds() const;

private:
    std::vector<uint8_t> m_pcm;
    uint32_t             m_sampleRate = 0;
    uint16_t             m_channels = 0;
    uint16_t             m_bitsPerSample = 0;
    uint16_t             m_blockAlign = 0;
    uint64_t             m_totalFrames = 0;

    HWAVEOUT             m_hwo = nullptr;
    WAVEHDR              m_hdr{};
    bool                 m_prepared = false;
    bool                 m_playing = false;
    bool                 m_paused = false;
    bool                 m_muted = false;
    bool                 m_loop = true;
};

} // namespace nagi

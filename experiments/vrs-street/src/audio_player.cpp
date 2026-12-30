/* Copyright (c) 2026 D-Ogi */
/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0 */
#include "audio_player.h"

#include <cmath>
#include <cstring>
#include <fstream>

namespace nagi {

static constexpr DWORD kDefaultVolume = 0xB800B800u; // ~72% stereo gain (crisp, no clipping)

AudioPlayer::~AudioPlayer() {
    Stop();
}

bool AudioPlayer::LoadWav(const std::string& path, std::string& outError) {
    Stop();
    m_pcm.clear();
    m_sampleRate = 0;
    m_channels = 0;
    m_bitsPerSample = 0;
    m_blockAlign = 0;
    m_totalFrames = 0;

    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs) {
        outError = "cannot open WAV: " + path;
        return false;
    }
    const std::streamoff fileLen = ifs.tellg();
    if (fileLen < 44) {
        outError = "WAV file too small";
        return false;
    }
    ifs.seekg(0, std::ios::beg);

    char riff[12]{};
    if (!ifs.read(riff, 12) || std::memcmp(riff, "RIFF", 4) != 0 || std::memcmp(riff + 8, "WAVE", 4) != 0) {
        outError = "not a RIFF/WAVE file";
        return false;
    }

    bool gotFmt = false;
    bool gotData = false;
    uint16_t audioFormat = 0;

    while (ifs && (std::streamoff)ifs.tellg() + 8 <= fileLen) {
        char chunkId[4]{};
        uint32_t chunkSize = 0;
        if (!ifs.read(chunkId, 4) || !ifs.read((char*)&chunkSize, 4)) break;
        const std::streamoff chunkDataStart = ifs.tellg();
        if (chunkDataStart + (std::streamoff)chunkSize > fileLen) break;

        if (std::memcmp(chunkId, "fmt ", 4) == 0 && chunkSize >= 16) {
            uint32_t byteRate = 0;
            ifs.read((char*)&audioFormat, 2);
            ifs.read((char*)&m_channels, 2);
            ifs.read((char*)&m_sampleRate, 4);
            ifs.read((char*)&byteRate, 4);
            ifs.read((char*)&m_blockAlign, 2);
            ifs.read((char*)&m_bitsPerSample, 2);
            gotFmt = true;
        } else if (std::memcmp(chunkId, "data", 4) == 0 && chunkSize > 0) {
            m_pcm.resize(chunkSize);
            if (!ifs.read((char*)m_pcm.data(), (std::streamsize)chunkSize)) {
                m_pcm.clear();
                outError = "truncated WAV data chunk";
                return false;
            }
            gotData = true;
        }

        std::streamoff nextPos = chunkDataStart + (std::streamoff)chunkSize + (chunkSize & 1u);
        ifs.seekg(nextPos, std::ios::beg);
    }

    if (!gotFmt || !gotData) {
        m_pcm.clear();
        outError = "missing fmt or data chunk in WAV";
        return false;
    }
    if (audioFormat != 1 || (m_bitsPerSample != 16 && m_bitsPerSample != 8) ||
        m_channels == 0 || m_channels > 2 || m_sampleRate == 0 || m_blockAlign == 0) {
        m_pcm.clear();
        outError = "unsupported WAV format (need 8/16-bit PCM mono/stereo)";
        return false;
    }

    m_totalFrames = m_pcm.size() / m_blockAlign;
    if (m_totalFrames == 0) {
        m_pcm.clear();
        outError = "empty WAV data";
        return false;
    }
    return true;
}

bool AudioPlayer::Start(bool loop, std::string& outError) {
    Stop();
    if (!IsLoaded()) {
        outError = "no WAV loaded";
        return false;
    }
    if (waveOutGetNumDevs() == 0) {
        outError = "no audio output device";
        return false;
    }

    WAVEFORMATEX wf{};
    wf.wFormatTag      = WAVE_FORMAT_PCM;
    wf.nChannels       = m_channels;
    wf.nSamplesPerSec  = m_sampleRate;
    wf.wBitsPerSample  = m_bitsPerSample;
    wf.nBlockAlign     = m_blockAlign;
    wf.nAvgBytesPerSec = m_sampleRate * m_blockAlign;

    MMRESULT mr = waveOutOpen(&m_hwo, WAVE_MAPPER, &wf, 0, 0, CALLBACK_NULL);
    if (mr != MMSYSERR_NOERROR || !m_hwo) {
        m_hwo = nullptr;
        outError = "waveOutOpen failed (code " + std::to_string((unsigned)mr) + ")";
        return false;
    }

    waveOutSetVolume(m_hwo, m_muted ? 0u : kDefaultVolume);

    std::memset(&m_hdr, 0, sizeof(m_hdr));
    m_hdr.lpData         = (LPSTR)m_pcm.data();
    m_hdr.dwBufferLength = (DWORD)m_pcm.size();
    m_hdr.dwFlags        = loop ? (WHDR_BEGINLOOP | WHDR_ENDLOOP) : 0u;
    m_hdr.dwLoops        = loop ? 0xFFFFFFFFu : 1u;

    mr = waveOutPrepareHeader(m_hwo, &m_hdr, sizeof(m_hdr));
    if (mr != MMSYSERR_NOERROR) {
        waveOutClose(m_hwo);
        m_hwo = nullptr;
        outError = "waveOutPrepareHeader failed";
        return false;
    }
    m_prepared = true;

    mr = waveOutWrite(m_hwo, &m_hdr, sizeof(m_hdr));
    if (mr != MMSYSERR_NOERROR) {
        Stop();
        outError = "waveOutWrite failed";
        return false;
    }

    m_loop    = loop;
    m_playing = true;
    m_paused  = false;
    return true;
}

void AudioPlayer::Stop() {
    if (m_hwo) {
        waveOutReset(m_hwo);
        if (m_prepared) {
            waveOutUnprepareHeader(m_hwo, &m_hdr, sizeof(m_hdr));
            m_prepared = false;
        }
        waveOutClose(m_hwo);
        m_hwo = nullptr;
    }
    m_playing = false;
    m_paused  = false;
}

void AudioPlayer::SetPaused(bool paused) {
    if (!m_hwo || !m_playing || m_paused == paused) return;
    if (paused) {
        waveOutPause(m_hwo);
    } else {
        waveOutRestart(m_hwo);
    }
    m_paused = paused;
}

void AudioPlayer::SetMuted(bool muted) {
    m_muted = muted;
    if (m_hwo) {
        waveOutSetVolume(m_hwo, m_muted ? 0u : kDefaultVolume);
    }
}

double AudioPlayer::GetPlaybackSeconds() const {
    if (!m_hwo || !m_playing || m_sampleRate == 0 || m_totalFrames == 0) return -1.0;
    MMTIME mt{};
    mt.wType = TIME_SAMPLES;
    if (waveOutGetPosition(m_hwo, &mt, sizeof(mt)) != MMSYSERR_NOERROR) return -1.0;

    uint64_t playedSamples = 0;
    if (mt.wType == TIME_SAMPLES) {
        playedSamples = (uint64_t)mt.u.sample;
    } else if (mt.wType == TIME_BYTES && m_blockAlign > 0) {
        playedSamples = (uint64_t)mt.u.cb / m_blockAlign;
    } else if (mt.wType == TIME_MS) {
        double sec = (double)mt.u.ms * 0.001;
        double dur = DurationSeconds();
        return (m_loop && dur > 0.0) ? std::fmod(sec, dur) : sec;
    } else {
        return -1.0;
    }

    if (m_loop) {
        playedSamples %= m_totalFrames;
    } else if (playedSamples > m_totalFrames) {
        playedSamples = m_totalFrames;
    }
    return (double)playedSamples / (double)m_sampleRate;
}

} // namespace nagi

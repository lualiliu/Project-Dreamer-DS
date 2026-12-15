/*
    Copyright 2022-2024 Hydr8gon

    This file is part of Project DS.

    Project DS is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published
    by the Free Software Foundation, either version 3 of the License,
    or (at your option) any later version.

    Project DS is distributed in the hope that it will be useful, but
    WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the GNU
    General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Project DS. If not, see <https://www.gnu.org/licenses/>.
*/

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <maxmod9.h>
#include <nds.h>

#include "vorbis/codec.h"

#include "audio.h"
#include "soundbank.h"

struct AdpcmHeader
{
    char magic[4];       // "ADPC"
    uint16_t channels;   // 2
    uint16_t blockAlign; // Bytes per block (e.g. 1024)
    uint32_t sampleRate; // 22050
    uint32_t numSamples; // Total stereo sample frames
};

static const int8_t imaIndexTable[16] =
{
    -1, -1, -1, -1, 2, 4, 6, 8,
    -1, -1, -1, -1, 2, 4, 6, 8
};

static const int16_t imaStepTable[89] =
{
        7,     8,     9,    10,    11,    12,    13,    14,    16,    17,
       19,    21,    23,    25,    28,    31,    34,    37,    41,    45,
       50,    55,    60,    66,    73,    80,    88,    97,   107,   118,
      130,   143,   157,   173,   190,   209,   230,   253,   279,   307,
      337,   371,   408,   449,   494,   544,   598,   658,   724,   796,
      876,   963,  1060,  1166,  1282,  1411,  1552,  1707,  1878,  2066,
     2272,  2499,  2749,  3024,  3327,  3660,  4026,  4428,  4871,  5358,
     5894,  6484,  7132,  7845,  8630,  9493, 10442, 11487, 12635, 13899,
    15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767
};

static mm_stream stream;
static FILE *song = nullptr;
static int lagConfig = 0;
static int songWait = 0;
static int songOffset = 0;
static uint32_t songRate = AUDIO_SAMPLE_RATE;
static bool songActive = false; // true while maxmod stream is open
static bool songLoop = true;    // menu BGM loops; gameplay should not
static uint32_t samplesBase = 0; // audible samples played before last pause/resume
static uint32_t samplesFilled = 0; // stereo frames requested by the stream callback
static uint32_t songLength = 0; // total stereo frames (ADPCM header); 0 if unknown

static bool isAdpcm = false;
static long songDataStart = 0; // file offset after optional ADPCM header
static int32_t adpcmPred[2] = {};
static int32_t adpcmIndex[2] = {};
static uint8_t adpcmInBuf[1024];
static char audioFileBuf[16384] __attribute__((aligned(4)));

static void applyStreamRate(uint32_t rate)
{
    if (rate < 1024 || rate > 32768)
        rate = AUDIO_SAMPLE_RATE;
    songRate = rate;
    stream.sampling_rate = rate;
}

static void rewindSongData()
{
    fseek(song, songDataStart, SEEK_SET);
    if (isAdpcm)
    {
        adpcmPred[0] = adpcmPred[1] = 0;
        adpcmIndex[0] = adpcmIndex[1] = 0;
    }
}

// Hit SFX: one-shot via mmEffectEx + soundbank sample (FIFO_MAXMOD).
// Immediate HW-channel playback — not mixed into the large stream buffer.
// Do NOT use soundPlaySample: it busy-waits on FIFO_SOUND and hangs melonDS.
static mm_sfxhand hitHandle = 0;
static bool hitSfxReady = false;

static inline int16_t decodeImaNibble(uint8_t nibble, int ch)
{
    int32_t step = imaStepTable[adpcmIndex[ch]];
    int32_t diff = step >> 3;
    if (nibble & 1) diff += step >> 2;
    if (nibble & 2) diff += step >> 1;
    if (nibble & 4) diff += step;
    if (nibble & 8) diff = -diff;

    int32_t pred = adpcmPred[ch] + diff;
    if (pred > 32767) pred = 32767;
    else if (pred < -32768) pred = -32768;
    adpcmPred[ch] = pred;

    int32_t idx = adpcmIndex[ch] + imaIndexTable[nibble & 0xF];
    if (idx < 0) idx = 0;
    else if (idx > 88) idx = 88;
    adpcmIndex[ch] = idx;

    return static_cast<int16_t>(pred);
}

static void readSamples(int16_t *out, size_t stereoFrames)
{
    if (!isAdpcm)
    {
        size_t remain = stereoFrames * 2;
        while (remain > 0)
        {
            size_t got = fread(out, sizeof(int16_t), remain, song);
            out += got;
            remain -= got;
            if (remain == 0)
                break;
            if (got == 0)
            {
                if (!songLoop)
                {
                    memset(out, 0, remain * sizeof(int16_t));
                    break;
                }
                // EOF: loop from start so title / short previews keep playing
                rewindSongData();
                continue;
            }
        }
        return;
    }

    // Simple continuous stereo IMA-ADPCM: 1 byte = L nibble (low) + R nibble (high)
    size_t remain = stereoFrames;
    while (remain > 0)
    {
        size_t chunk = (remain < sizeof(adpcmInBuf)) ? remain : sizeof(adpcmInBuf);
        size_t got = fread(adpcmInBuf, 1, chunk, song);
        for (size_t i = 0; i < got; i++)
        {
            uint8_t b = adpcmInBuf[i];
            *out++ = decodeImaNibble(b & 0x0F, 0);
            *out++ = decodeImaNibble((b >> 4) & 0x0F, 1);
        }
        remain -= got;
        if (got < chunk)
        {
            if (!songLoop)
            {
                memset(out, 0, remain * 2 * sizeof(int16_t));
                break;
            }
            // EOF: rewind ADPCM state + data and keep filling the request
            long before = ftell(song);
            rewindSongData();
            if (ftell(song) == before)
            {
                memset(out, 0, remain * 2 * sizeof(int16_t));
                break;
            }
        }
    }
}

static mm_word audioCallback(mm_word length, mm_addr dest, mm_stream_formats format)
{
    (void)format;
    int16_t *out = reinterpret_cast<int16_t *>(dest);
    samplesFilled += length;

    // Prepend the stream with empty data if delayed
    if (songWait > 0)
    {
        songWait -= length * 4;
        memset(dest, 0, length * 4);
        if (songWait >= 0)
            return length;
        size_t frames = static_cast<size_t>(-songWait / 4);
        readSamples(out + (length - frames) * 2, frames);
        return length;
    }

    // Load more samples from file
    readSamples(out, length);
    return length;
}

void audioInit()
{
    // ~93ms stereo buffer: enough to absorb PV LZ4 spikes without the 371ms
    // delay / 64KB alloc of an 8192-frame buffer (also keeps maxmod timer math tidy).
    applyStreamRate(AUDIO_SAMPLE_RATE);
    stream.buffer_length = 2048;
    stream.callback      = audioCallback;
    stream.format        = MM_STREAM_16BIT_STEREO;
    stream.timer         = MM_TIMER0;
    stream.manual        = true;

    // Never call soundEnable()/soundPlaySample() alongside maxmod: soundPlaySample
    // busy-waits on FIFO_SOUND forever if ARM7 does not ACK (observed on melonDS).
    mmLoadEffect(SFX_HIT);
    hitHandle = 0;
    hitSfxReady = true;
}

void playHitSfx()
{
    if (!hitSfxReady)
        return;

    // One-shot on a free HW channel via maxmod (immediate; not stream-buffered)
    mm_sound_effect sfx = {};
    sfx.id = SFX_HIT;
    sfx.rate = 1024;
    sfx.handle = hitHandle; // recycle prior hit channel for clean retrigger
    sfx.volume = 255;
    sfx.panning = 128;
    hitHandle = mmEffectEx(&sfx);
}

void setLagConfig(int ms)
{
    // Byte offset in stereo PCM16 terms at the active stream rate
    // (ADPCM seek divides by 4 to convert bytes → stereo frames).
    lagConfig = static_cast<int>((songRate * 4u * static_cast<uint32_t>(ms) / 1000u) & ~0x3u);
}

void playSong(std::string &name, bool loop)
{
    // Close any existing stream before reopening (restart / track change)
    if (song)
    {
        mmStreamClose();
        songActive = false;
        fclose(song);
        song = nullptr;
    }
    songOffset = 0;
    songDataStart = 0;
    songLoop = loop;
    samplesBase = 0;
    samplesFilled = 0;
    songLength = 0;
    isAdpcm = false;
    adpcmPred[0] = adpcmPred[1] = 0;
    adpcmIndex[0] = adpcmIndex[1] = 0;
    applyStreamRate(AUDIO_SAMPLE_RATE);

    // Open and play a PCM or ADPCM file if it exists
    if ((song = fopen(name.c_str(), "rb")))
    {
        setvbuf(song, audioFileBuf, _IOFBF, sizeof(audioFileBuf));
        AdpcmHeader hdr = {};
        if (fread(&hdr, 1, sizeof(AdpcmHeader), song) == sizeof(AdpcmHeader) &&
            memcmp(hdr.magic, "ADPC", 4) == 0)
        {
            isAdpcm = true;
            songDataStart = sizeof(AdpcmHeader);
            songLength = hdr.numSamples;
            // Honor embedded rate so a mismatched encode cannot play at half/double speed
            applyStreamRate(hdr.sampleRate ? hdr.sampleRate : AUDIO_SAMPLE_RATE);
            if ((songWait = lagConfig) < 0)
                fseek(song, songDataStart + (-lagConfig / 4), SEEK_SET);
        }
        else
        {
            fseek(song, 0, SEEK_SET);
            songDataStart = 0;
            // Raw stereo PCM16: estimate length from file size
            long here = ftell(song);
            fseek(song, 0, SEEK_END);
            long end = ftell(song);
            fseek(song, 0, SEEK_SET);
            if (end > here)
                songLength = static_cast<uint32_t>((end - here) / 4);
            if ((songWait = lagConfig) < 0)
                fseek(song, -lagConfig, SEEK_SET);
        }
        mmStreamOpen(&stream);
        songActive = true;
    }
}

void resumeSong()
{
    // Resume the audio stream if it's loaded
    if (song)
    {
        fseek(song, songOffset, SEEK_SET);
        samplesFilled = 0;
        mmStreamOpen(&stream);
        songActive = true;
    }
}

void updateSong()
{
    // Update the audio stream if it's loaded
    if (song && songActive)
        mmStreamUpdate();
}

void stopSong()
{
    // Stop the audio stream if it's loaded
    if (song)
    {
        if (songActive)
        {
            // Snapshot audible time; reopen resets the fill counter
            samplesBase = songSamplesPlayed();
            mmStreamClose();
            samplesFilled = 0;
        }
        songActive = false;
        songOffset = ftell(song);
    }
}

bool songPlaying()
{
    return song && songActive;
}

uint32_t songLengthSamples()
{
    return songLength;
}

bool songReachedEnd()
{
    if (songLength == 0)
        return !songPlaying();
    return songSamplesPlayed() >= songLength;
}

uint32_t songSampleRate()
{
    return songRate;
}

uint32_t songSamplesPlayed()
{
    if (!songPlaying())
        return samplesBase;

    // Callback fills the ring buffer ahead of audible output. Chart/judgment
    // must follow what the player hears, not prefetched samples.
    uint32_t filled = samplesFilled;
    uint32_t latency = stream.buffer_length;
    uint32_t audible = (filled > latency) ? (filled - latency) : 0;
    return samplesBase + audible;
}

bool convertSong(std::string &src, std::string &dst)
{
    // Attempt to load an OGG file for conversion
    if (FILE *oggFile = fopen(src.c_str(), "rb"))
    {
        ogg_sync_state   oy;
        ogg_stream_state os;
        ogg_page         og;
        ogg_packet       op;

        vorbis_info      vi;
        vorbis_comment   vc;
        vorbis_dsp_state vd;
        vorbis_block     vb;

        // Get the file size for progress tracking
        fseek(oggFile, 0, SEEK_END);
        size_t oggSize = ftell(oggFile);
        fseek(oggFile, 0, SEEK_SET);

        // Read the first block from the OGG file
        ogg_sync_init(&oy);
        char *buffer = ogg_sync_buffer(&oy, 4096);
        size_t bytes = fread(buffer, sizeof(uint8_t), 4096, oggFile);
        ogg_sync_wrote(&oy, bytes);

        // Initialize the stream and get the first page
        ogg_sync_pageout(&oy, &og);
        ogg_stream_init(&os, ogg_page_serialno(&og));
        ogg_stream_pagein(&os, &og);
        ogg_stream_packetout(&os, &op);

        // Initialize the decoder with the initial header
        vorbis_info_init(&vi);
        vorbis_comment_init(&vc);
        vorbis_synthesis_headerin(&vi, &vc, &op);
        vorbis_synthesis_halfrate(&vi, 1);

        printf("Converting to PCM16...\n");

        int i = 0;
        FILE *pcmFile = fopen(dst.c_str(), "wb");

        // Decode until the end of the file is reached
        while (true)
        {
            // Read more blocks from the OGG file and track progress
            if (!ogg_sync_pageout(&oy, &og))
            {
                buffer = ogg_sync_buffer(&oy, 4096);
                bytes = fread(buffer, sizeof(uint8_t), 4096, oggFile);
                if (bytes == 0) break;
                ogg_sync_wrote(&oy, bytes);
                printf("\x1b[1;0H%ld%%\n", ftell(oggFile) * 100 / oggSize);
                continue;
            }

            // Get another page
            ogg_stream_pagein(&os, &og);

            while (ogg_stream_packetout(&os, &op))
            {
                // Get the comment and codebook headers and finish initializing the decoder
                if (i < 2)
                {
                    vorbis_synthesis_headerin(&vi, &vc, &op);
                    if (++i < 2) continue;
                    vorbis_synthesis_init(&vd, &vi);
                    vorbis_block_init(&vd, &vb);
                    break;
                }

                // Decode a packet
                vorbis_synthesis(&vb, &op);
                vorbis_synthesis_blockin(&vd, &vb);

                float **pcm;

                while (int samples = vorbis_synthesis_pcmout(&vd, &pcm))
                {
                    // Convert floats and combine channels to produce stereo PCM16
                    int16_t conv[2048] = {};
                    for (int j = 0; j < samples; j++)
                    {
                        for (int c = 0; c < std::min(4, vi.channels); c += 2)
                        {
                            conv[j * 2 + 0] += pcm[c + 0][j] * 32767.0f;
                            conv[j * 2 + 1] += pcm[c + 1][j] * 32767.0f;
                        }
                    }

                    // Write the converted data to file
                    fwrite(conv, sizeof(int16_t), samples * 2, pcmFile);
                    vorbis_synthesis_read(&vd, samples);
                }
            }
        }

        fclose(pcmFile);
        fclose(oggFile);

        printf("Done!\n");
        return true;
    }

    return false;
}

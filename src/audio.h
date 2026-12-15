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

#ifndef AUDIO_H
#define AUDIO_H

#include <cstdint>
#include <string>

// Stream + ADPCM asset rate (must match tools/rebuild_assets.py PCM_RATE)
static const uint32_t AUDIO_SAMPLE_RATE = 22050;

extern void audioInit();
extern void setLagConfig(int ms);

extern void playSong(std::string &name, bool loop = true);
extern void resumeSong();
extern void updateSong();
extern void stopSong();
extern void playHitSfx();

// Playback clock for A/V lock (samples since mmStreamOpen; 0 if idle)
extern bool songPlaying();
extern bool songReachedEnd();
extern uint32_t songSampleRate();
extern uint32_t songSamplesPlayed();
extern uint32_t songLengthSamples();

extern bool convertSong(std::string &src, std::string &dst);

#endif // AUDIO_H

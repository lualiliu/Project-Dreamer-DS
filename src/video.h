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

#ifndef VIDEO_H
#define VIDEO_H

#include <string>

extern void videoInit();
extern void showMenuBackground();
extern void hideMenuBackground();

extern void showTitleTop();
extern void showTitleBottom(bool visible);
extern void hideTitleScreen();
extern void showResultsTop();

extern void showRandomLoadArt();
extern void hideLoadArt();

extern void playVideo(const std::string &pcmName);
extern void pauseVideo();
extern void resumeVideo();
extern void updateVideo();
extern void stopVideo();
extern bool videoPlaying();

#endif // VIDEO_H

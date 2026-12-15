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

#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <nds.h>

#include "audio.h"
#include "npl4.h"
#include "video.h"

struct VideoHeader
{
    char magic[4];      // "PDSV"
    uint16_t width;     // Frame width (1..256)
    uint16_t height;    // Frame height (1..192)
    uint16_t fps;       // Target FPS (1..60)
    uint16_t flags;     // Bit 0: alpha bit set; Bit 1: MJPEG; Bit 2: LZ4(+XOR) frames
    uint32_t frames;    // Total frames (0 = auto)
};

// Per-frame packet for flags bit 2:
//   uint32_t size;
//   uint32_t frameFlags; // bit0 = LZ4 compressed, bit1 = XOR delta vs previous
static const uint32_t FRAME_FLAG_LZ4   = 1u;
static const uint32_t FRAME_FLAG_DELTA = 2u;

// Menu background needs a full 256x192 bitmap; PV frames are 128x96 LZ4+XOR.
static const unsigned VID_LZ4_MAX_W = 128;
static const unsigned VID_LZ4_MAX_H = 96;
static const size_t VID_LZ4_MAX_BYTES = VID_LZ4_MAX_W * VID_LZ4_MAX_H * sizeof(uint16_t);

static int videoBg = -1;
static uint16_t *videoVram = nullptr;
static FILE *videoFile = nullptr;
static uint16_t frameBufMem[256 * 192] __attribute__((aligned(4)));
static uint16_t prevFrameMem[VID_LZ4_MAX_W * VID_LZ4_MAX_H] __attribute__((aligned(4)));
static uint16_t *frameBuf = nullptr;
static uint8_t lz4Buf[VID_LZ4_MAX_BYTES] __attribute__((aligned(4)));
static uint8_t decodeScratch[VID_LZ4_MAX_BYTES] __attribute__((aligned(4)));

static uint16_t videoWidth = 256;
static uint16_t videoHeight = 192;
static uint16_t videoFps = 15;
static uint16_t videoFlags = 0;
static uint32_t videoFrames = 0;
static uint32_t currentFrame = 0;
static uint32_t frameAccum = 0;
static size_t frameBytes = 0;
static bool videoPaused = false;
static bool havePrevFrame = false;

static std::string toVideoPath(const std::string &pcmName)
{
    size_t slash = pcmName.find_last_of('/');
    std::string base = (slash == std::string::npos) ? pcmName : pcmName.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos)
        base = base.substr(0, dot);
    return "nitro:/vid/" + base + ".vid";
}

static void blitFrameToVram()
{
    DC_FlushRange(frameBuf, frameBytes);

    if (videoWidth == 256)
    {
        dmaCopy(frameBuf, videoVram, frameBytes);
    }
    else
    {
        size_t rowBytes = videoWidth * sizeof(uint16_t);
        for (uint16_t y = 0; y < videoHeight; y++)
            dmaCopy(frameBuf + y * videoWidth, videoVram + y * 256, rowBytes);
    }
}

static void applyOpaqueBit()
{
    if (videoFlags & 1)
        return;
    uint32_t *ptr = reinterpret_cast<uint32_t *>(frameBuf);
    size_t words = frameBytes / 4;
    for (size_t i = 0; i < words; i++)
        ptr[i] |= 0x80008000u;
}

static bool readLz4Frame(bool blit)
{
    uint32_t size = 0;
    uint32_t frameFlags = 0;
    if (fread(&size, sizeof(uint32_t), 1, videoFile) != 1 || size == 0 || size > sizeof(lz4Buf))
        return false;
    if (fread(&frameFlags, sizeof(uint32_t), 1, videoFile) != 1)
        return false;
    if (fread(lz4Buf, 1, size, videoFile) < size)
        return false;

    uint8_t *decoded = decodeScratch;
    if (frameFlags & FRAME_FLAG_LZ4)
    {
        if (!npl_decode(lz4Buf, size, decoded, static_cast<unsigned>(frameBytes)))
            return false;
    }
    else
    {
        if (size != frameBytes)
            return false;
        memcpy(decoded, lz4Buf, frameBytes);
    }

    if (frameFlags & FRAME_FLAG_DELTA)
    {
        if (!havePrevFrame)
            return false;
        uint32_t *dst = reinterpret_cast<uint32_t *>(frameBuf);
        const uint32_t *src = reinterpret_cast<const uint32_t *>(decoded);
        const uint32_t *prev = reinterpret_cast<const uint32_t *>(prevFrameMem);
        size_t words = frameBytes / 4;
        for (size_t i = 0; i < words; i++)
            dst[i] = src[i] ^ prev[i];
    }
    else
    {
        memcpy(frameBuf, decoded, frameBytes);
    }

    memcpy(prevFrameMem, frameBuf, frameBytes);
    havePrevFrame = true;
    currentFrame++;

    applyOpaqueBit();
    if (blit)
        blitFrameToVram();
    return true;
}

static bool readRawFrame(bool blit)
{
    size_t readBytes = fread(frameBuf, 1, frameBytes, videoFile);
    if (readBytes < frameBytes)
        return false;

    currentFrame++;
    applyOpaqueBit();
    if (blit)
        blitFrameToVram();
    return true;
}

static bool readAndBlitFrame()
{
    if (!videoFile || !frameBuf || !videoVram)
        return false;

    if (videoFrames > 0 && currentFrame >= videoFrames)
        return false;

    if (videoFlags & 4)
        return readLz4Frame(true);

    return readRawFrame(true);
}

static bool skipFrames(uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (videoFrames > 0 && currentFrame >= videoFrames)
            return false;

        if (videoFlags & 4)
        {
            // Must decode to keep XOR previous-frame state coherent
            if (!readLz4Frame(false))
                return false;
        }
        else
        {
            if (fseek(videoFile, static_cast<long>(frameBytes), SEEK_CUR) != 0)
                return false;
            currentFrame++;
        }
    }
    return true;
}

void videoInit()
{
    // Initialize BG3 as a 16-bit direct-color bitmap background behind sprites
    videoBg = bgInit(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    bgSetPriority(videoBg, 3);
    bgHide(videoBg);
    videoVram = bgGetGfxPtr(videoBg);
    dmaFillHalfWords(0, videoVram, 256 * 192 * sizeof(uint16_t));
}

void showMenuBackground()
{
    stopVideo();
    if (videoBg < 0 || !videoVram)
        return;

    FILE *f = fopen("nitro:/menu_top.bin", "rb");
    if (!f)
        return;

    const size_t imgBytes = 256 * 192 * sizeof(uint16_t);
    if (fread(frameBufMem, 1, imgBytes, f) == imgBytes)
    {
        DC_FlushRange(frameBufMem, imgBytes);
        bgSetScale(videoBg, 256, 256);
        bgSetScroll(videoBg, 0, 0);
        bgUpdate();
        dmaCopy(frameBufMem, videoVram, imgBytes);
        bgShow(videoBg);
    }
    fclose(f);
}

void hideMenuBackground()
{
    if (videoBg >= 0)
        bgHide(videoBg);
}

static int titleSubBg = -1;

static bool loadBmp16ToBg(int bgId, const char *path)
{
    uint16_t *vram = bgGetGfxPtr(bgId);
    if (!vram)
        return false;

    FILE *f = fopen(path, "rb");
    if (!f)
        return false;

    const size_t imgBytes = 256 * 192 * sizeof(uint16_t);
    bool ok = (fread(frameBufMem, 1, imgBytes, f) == imgBytes);
    fclose(f);
    if (!ok)
        return false;

    DC_FlushRange(frameBufMem, imgBytes);
    bgSetScale(bgId, 256, 256);
    bgSetScroll(bgId, 0, 0);
    bgUpdate();
    dmaCopy(frameBufMem, vram, imgBytes);
    return true;
}

void showTitleTop()
{
    stopVideo();
    if (videoBg < 0 || !videoVram)
        return;

    if (loadBmp16ToBg(videoBg, "nitro:/title_top.bin"))
        bgShow(videoBg);
}

void showResultsTop()
{
    stopVideo();
    if (videoBg < 0 || !videoVram)
        return;

    if (loadBmp16ToBg(videoBg, "nitro:/results_top.bin"))
        bgShow(videoBg);
}

// libnds bg ids: main 0..3, sub 4..7. bgHide(0) disables MAIN BG0 — not the sub console.
static void hideSubOverlayLayers()
{
    bgHide(4); // sub BG0 (console)
    bgHide(5); // sub BG1
    bgHide(6); // sub BG2
}

void showTitleBottom(bool visible)
{
    // Keep a RAM copy so blink can restore without re-opening nitroFS
    static uint16_t titleStartBuf[256 * 192] __attribute__((aligned(4)));
    static bool titleStartLoaded = false;
    const size_t imgBytes = 256 * 192 * sizeof(uint16_t);
    // Opaque white (BGR555 + alpha bit) for empty blink frames
    const uint16_t whitePx = (uint16_t)(1u << 15) | (31u << 10) | (31u << 5) | 31u;

    // Console stays in DISPCNT unless we hide sub layer 0 (id 4). Leaving it on while
    // BG3 reuses VRAM_C as 16bpp makes BG0 interpret bitmap bytes as tiles and cover
    // PRESS START with a white/garbage layer (same priority → lower BG# wins).
    hideSubOverlayLayers();

    if (titleSubBg < 0)
    {
        // Same path as title_top: BG3 16-bit bitmap @ mapBase 0, 1:1 scale
        BG_PALETTE_SUB[0] = ARGB16(1, 31, 31, 31);
        titleSubBg = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
        bgSetPriority(titleSubBg, 0);
        bgSetScale(titleSubBg, 256, 256);
        bgSetScroll(titleSubBg, 0, 0);
        titleStartLoaded = loadBmp16ToBg(titleSubBg, "nitro:/title_start.bin");
        if (titleStartLoaded)
            memcpy(titleStartBuf, frameBufMem, imgBytes);
        else
            dmaFillHalfWords(whitePx, bgGetGfxPtr(titleSubBg), imgBytes);
        // Clear unused bottom band of the 256x256 bitmap to opaque white
        uint16_t *vram = bgGetGfxPtr(titleSubBg);
        if (vram)
            dmaFillHalfWords(whitePx, vram + 256 * 192, 256 * 64 * sizeof(uint16_t));
    }

    uint16_t *vram = bgGetGfxPtr(titleSubBg);
    if (vram && titleStartLoaded)
    {
        // Blink: text on white ↔ solid white (never bgHide — that left a black void)
        if (visible)
        {
            DC_FlushRange(titleStartBuf, imgBytes);
            dmaCopy(titleStartBuf, vram, imgBytes);
        }
        else
        {
            dmaFillHalfWords(whitePx, vram, imgBytes);
        }
    }

    bgShow(titleSubBg);
    bgUpdate();
}

void hideTitleScreen()
{
    // Opaque black so any leftover bitmap scanlines don't flash garbage
    const uint16_t blackPx = (uint16_t)(1u << 15);

    if (videoBg >= 0)
    {
        uint16_t *vram = bgGetGfxPtr(videoBg);
        if (vram)
            dmaFillHalfWords(blackPx, vram, 256 * 192 * sizeof(uint16_t));
        bgHide(videoBg);
    }

    if (titleSubBg >= 0)
    {
        uint16_t *vram = bgGetGfxPtr(titleSubBg);
        if (vram)
            dmaFillHalfWords(blackPx, vram, 256 * 192 * sizeof(uint16_t));
        bgHide(titleSubBg);
        titleSubBg = -1;
    }

    // Restore console + song-list 8bpp BG3 (mapBase 4) used by menuInit.
    // Leaving BG3 in 16bpp@mapBase0 after loadart would cover song list / lyrics.
    consoleInit(nullptr, 0, BgType_Text4bpp, BgSize_T_256x256, 16, 0, false, true);
    int subBg3 = bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 4, 0);
    bgSetPriority(subBg3, 3);
    bgHide(subBg3);
    bgUpdate();
}

static bool loadBmp16HalfToBg(int bgId, FILE *f)
{
    uint16_t *vram = bgGetGfxPtr(bgId);
    if (!vram || !f)
        return false;

    const size_t imgBytes = 256 * 192 * sizeof(uint16_t);
    if (fread(frameBufMem, 1, imgBytes, f) != imgBytes)
        return false;

    DC_FlushRange(frameBufMem, imgBytes);
    bgSetScale(bgId, 256, 256);
    bgSetScroll(bgId, 0, 0);
    bgUpdate();
    dmaCopy(frameBufMem, vram, imgBytes);
    return true;
}

void showRandomLoadArt()
{
    stopVideo();
    if (videoBg < 0 || !videoVram)
        return;

    // Don't let menu/HUD sprites sit on top of the dual-screen portrait
    oamClear(&oamMain, 0, 0);
    oamClear(&oamSub, 0, 0);
    oamUpdate(&oamMain);
    oamUpdate(&oamSub);

    // Pick one of 24 dual-screen load arts (256x384 BGR555: top then bottom)
    int id = rand() % 24;
    char path[40];
    snprintf(path, sizeof(path), "nitro:/loadart/la_%02d.bin", id);

    FILE *f = fopen(path, "rb");
    if (!f)
        return;

    // Top 256x192 -> main engine BG3 (same path as title_top / menu_top)
    if (!loadBmp16HalfToBg(videoBg, f))
    {
        fclose(f);
        return;
    }
    bgShow(videoBg);

    // Bottom 256x192 -> sub engine BG3 16bpp (same path as title_start)
    // Must hide sub BG0..2: console tiles reinterpret VRAM_C and cover the bitmap.
    hideSubOverlayLayers();
    if (titleSubBg < 0)
    {
        titleSubBg = bgInitSub(3, BgType_Bmp16, BgSize_B16_256x256, 0, 0);
    }
    bgSetPriority(titleSubBg, 0);
    bgSetScale(titleSubBg, 256, 256);
    bgSetScroll(titleSubBg, 0, 0);

    const uint16_t blackPx = (uint16_t)(1u << 15);
    if (!loadBmp16HalfToBg(titleSubBg, f))
    {
        uint16_t *vram = bgGetGfxPtr(titleSubBg);
        if (vram)
            dmaFillHalfWords(blackPx, vram, 256 * 192 * sizeof(uint16_t));
    }
    // Clear unused band of the 256x256 bitmap (rows 192..255)
    {
        uint16_t *vram = bgGetGfxPtr(titleSubBg);
        if (vram)
            dmaFillHalfWords(blackPx, vram + 256 * 192, 256 * 64 * sizeof(uint16_t));
    }
    bgShow(titleSubBg);
    bgUpdate();
    fclose(f);

    // Keep art visible for a short beat so the transition is noticeable
    for (int i = 0; i < 20; i++)
        swiWaitForVBlank();
}

void hideLoadArt()
{
    hideTitleScreen();
}

void playVideo(const std::string &pcmName)
{
    stopVideo();

    std::string vidPath = toVideoPath(pcmName);
    videoFile = fopen(vidPath.c_str(), "rb");
    if (!videoFile)
        return;

    setvbuf(videoFile, nullptr, _IONBF, 0);

    VideoHeader hdr = {};
    size_t hdrRead = fread(&hdr, 1, sizeof(VideoHeader), videoFile);
    if (hdrRead == sizeof(VideoHeader) && memcmp(hdr.magic, "PDSV", 4) == 0 &&
        hdr.width > 0 && hdr.width <= 256 && hdr.height > 0 && hdr.height <= 192 &&
        hdr.fps > 0 && hdr.fps <= 60)
    {
        videoWidth  = hdr.width;
        videoHeight = hdr.height;
        videoFps    = hdr.fps;
        videoFlags  = hdr.flags;
        videoFrames = hdr.frames;
    }
    else
    {
        // Fallback: headerless raw BGR555LE 256x192 @ 15fps
        fseek(videoFile, 0, SEEK_SET);
        videoWidth  = 256;
        videoHeight = 192;
        videoFps    = 15;
        videoFlags  = 0;
        videoFrames = 0;
    }

    frameBytes = static_cast<size_t>(videoWidth) * videoHeight * sizeof(uint16_t);
    if (frameBytes > sizeof(frameBufMem) ||
        ((videoFlags & 4) && frameBytes > VID_LZ4_MAX_BYTES))
    {
        fclose(videoFile);
        videoFile = nullptr;
        return;
    }

    frameBuf = frameBufMem;
    currentFrame = 0;
    frameAccum = 0;
    videoPaused = false;
    havePrevFrame = false;

    // Scale smaller video resolutions to fill the 256x192 screen via hardware
    bgSetScale(videoBg, (videoWidth << 8) / 256, (videoHeight << 8) / 192);
    bgSetScroll(videoBg, 0, 0);
    bgUpdate();

    dmaFillHalfWords(0, videoVram, 256 * 192 * sizeof(uint16_t));
    bgShow(videoBg);

    // Display the first frame immediately
    readAndBlitFrame();
}

void pauseVideo()
{
    videoPaused = true;
}

void resumeVideo()
{
    videoPaused = false;
}

void updateVideo()
{
    if (!videoFile || videoPaused)
        return;

    uint32_t targetFrame = currentFrame;

    // Master clock = maxmod stream position. Keeps PV locked to audio on long
    // songs (VBlank-only advance drifts vs HW sample timer / emulator audio).
    if (songPlaying() && songSampleRate() > 0 && videoFps > 0)
    {
        uint64_t samples = songSamplesPlayed();
        targetFrame = static_cast<uint32_t>((samples * videoFps) / songSampleRate());
    }
    else
    {
        // Fallback when no stream (should be rare during PV playback)
        frameAccum += videoFps;
        if (frameAccum < 60)
            return;
        targetFrame = currentFrame + frameAccum / 60;
        frameAccum %= 60;
    }

    if (targetFrame <= currentFrame)
        return;

    uint32_t step = targetFrame - currentFrame;
    if (step > 1)
    {
        if (!skipFrames(step - 1))
        {
            fclose(videoFile);
            videoFile = nullptr;
            return;
        }
    }

    if (!readAndBlitFrame())
    {
        fclose(videoFile);
        videoFile = nullptr;
    }
}

bool videoPlaying()
{
    return videoFile != nullptr;
}

void stopVideo()
{
    if (videoFile)
    {
        fclose(videoFile);
        videoFile = nullptr;
    }

    frameBuf = nullptr;
    havePrevFrame = false;
    videoPaused = false;
    currentFrame = 0;
    frameAccum = 0;

    // Erase last PV/gameplay frame so a later bgShow cannot flash stale pixels
    if (videoBg >= 0)
    {
        if (videoVram)
        {
            const uint16_t blackPx = (uint16_t)(1u << 15);
            dmaFillHalfWords(blackPx, videoVram, 256 * 192 * sizeof(uint16_t));
        }
        bgSetScale(videoBg, 256, 256);
        bgSetScroll(videoBg, 0, 0);
        bgHide(videoBg);
        bgUpdate();
    }
}

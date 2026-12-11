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
#include <cstring>
#include <nds.h>

#include "tjpgd.h"
#include "video.h"

struct VideoHeader
{
    char magic[4];      // "PDSV"
    uint16_t width;     // Frame width (1..256)
    uint16_t height;    // Frame height (1..192)
    uint16_t fps;       // Target FPS (1..60)
    uint16_t flags;     // Bit 0: alpha bit set; Bit 1: MJPEG compressed
    uint32_t frames;    // Total frames (0 = auto)
};

struct JpegMemStream
{
    const uint8_t *data;
    size_t size;
    size_t pos;
};

static int videoBg = -1;
static uint16_t *videoVram = nullptr;
static FILE *videoFile = nullptr;
static uint16_t frameBufMem[256 * 192] __attribute__((aligned(4)));
static uint16_t *frameBuf = nullptr;
static uint8_t *jpegBuf = nullptr;
static size_t jpegBufCap = 0;
static uint8_t tjpgdWork[TJPGD_WORKSPACE_SIZE] __attribute__((aligned(4)));

static uint16_t videoWidth = 256;
static uint16_t videoHeight = 192;
static uint16_t videoFps = 15;
static uint16_t videoFlags = 0;
static uint32_t videoFrames = 0;
static uint32_t currentFrame = 0;
static uint32_t frameAccum = 0;
static size_t frameBytes = 0;
static bool videoPaused = false;

static std::string toVideoPath(const std::string &pcmName)
{
    size_t slash = pcmName.find_last_of('/');
    std::string base = (slash == std::string::npos) ? pcmName : pcmName.substr(slash + 1);
    size_t dot = base.find_last_of('.');
    if (dot != std::string::npos)
        base = base.substr(0, dot);
    return "nitro:/vid/" + base + ".vid";
}

static size_t tjpgdInFunc(JDEC *jd, uint8_t *buff, size_t nbyte)
{
    JpegMemStream *st = reinterpret_cast<JpegMemStream *>(jd->device);
    size_t remain = st->size - st->pos;
    if (nbyte > remain)
        nbyte = remain;
    if (buff && nbyte > 0)
        memcpy(buff, st->data + st->pos, nbyte);
    st->pos += nbyte;
    return nbyte;
}

static int tjpgdOutFunc(JDEC *jd, void *bitmap, JRECT *rect)
{
    const uint16_t *src = reinterpret_cast<const uint16_t *>(bitmap);
    int w = rect->right - rect->left + 1;
    int h = rect->bottom - rect->top + 1;

    for (int y = 0; y < h; y++)
    {
        int dy = rect->top + y;
        if (dy >= videoHeight)
            break;
        uint16_t *dst = frameBuf + dy * videoWidth + rect->left;
        for (int x = 0; x < w; x++)
        {
            // Convert RGB565 (R5 G6 B5) to NDS BGR555 + bit15 opaque
            uint16_t p = src[x];
            dst[x] = 0x8000u | ((p & 0x001Fu) << 10) | ((p >> 1) & 0x03E0u) | (p >> 11);
        }
        src += w;
    }
    return 1;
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

static bool skipMjpegFrames(uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (videoFrames > 0 && currentFrame >= videoFrames)
            return false;
        uint32_t jsz = 0;
        if (fread(&jsz, sizeof(uint32_t), 1, videoFile) != 1 || jsz == 0)
            return false;
        if (fseek(videoFile, static_cast<long>(jsz), SEEK_CUR) != 0)
            return false;
        currentFrame++;
    }
    return true;
}

static bool readAndBlitFrame()
{
    if (!videoFile || !frameBuf || !videoVram)
        return false;

    if (videoFrames > 0 && currentFrame >= videoFrames)
        return false;

    if (videoFlags & 2)
    {
        // MJPEG compressed frame: uint32_t size + JPEG bytes
        uint32_t jsz = 0;
        if (fread(&jsz, sizeof(uint32_t), 1, videoFile) != 1 || jsz == 0)
            return false;

        if (jsz > jpegBufCap)
        {
            delete[] jpegBuf;
            jpegBufCap = jsz + 4096;
            jpegBuf = new uint8_t[jpegBufCap];
        }

        if (fread(jpegBuf, 1, jsz, videoFile) < jsz)
            return false;

        currentFrame++;

        JpegMemStream st = { jpegBuf, jsz, 0 };
        JDEC jdec = {};
        if (jd_prepare(&jdec, tjpgdInFunc, tjpgdWork, sizeof(tjpgdWork), &st) == JDR_OK)
        {
            jdec.swap = 0;
            if (jd_decomp(&jdec, tjpgdOutFunc, 0) == JDR_OK)
                blitFrameToVram();
        }
        return true;
    }

    // Raw uncompressed BGR555LE frame
    size_t readBytes = fread(frameBuf, 1, frameBytes, videoFile);
    if (readBytes < frameBytes)
        return false;

    currentFrame++;

    if (!(videoFlags & 1))
    {
        uint32_t *ptr = reinterpret_cast<uint32_t *>(frameBuf);
        size_t words = frameBytes / 4;
        for (size_t i = 0; i < words; i++)
            ptr[i] |= 0x80008000u;
    }

    blitFrameToVram();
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
    frameBuf = frameBufMem;
    currentFrame = 0;
    frameAccum = 0;
    videoPaused = false;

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

    frameAccum += videoFps;
    if (frameAccum < 60)
        return;

    uint32_t step = frameAccum / 60;
    frameAccum %= 60;

    if (step > 1)
    {
        if (videoFlags & 2)
        {
            if (!skipMjpegFrames(step - 1))
            {
                fclose(videoFile);
                videoFile = nullptr;
                return;
            }
        }
        else
        {
            fseek(videoFile, static_cast<long>((step - 1) * frameBytes), SEEK_CUR);
            currentFrame += (step - 1);
        }
    }

    if (!readAndBlitFrame())
    {
        fclose(videoFile);
        videoFile = nullptr;
    }
}

void stopVideo()
{
    if (videoFile)
    {
        fclose(videoFile);
        videoFile = nullptr;
    }

    frameBuf = nullptr;

    if (jpegBuf)
    {
        delete[] jpegBuf;
        jpegBuf = nullptr;
        jpegBufCap = 0;
    }

    videoPaused = false;
    currentFrame = 0;
    frameAccum = 0;

    if (videoBg >= 0)
        bgHide(videoBg);
}

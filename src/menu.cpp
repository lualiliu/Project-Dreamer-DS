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
#include <cstdlib>
#include <dirent.h>
#include <vector>

#include <nds.h>

#include "cool.h"
#include "fine.h"
#include "safe.h"
#include "sad.h"
#include "miss.h"

#include "res_clear0.h"
#include "res_clear1.h"
#include "res_notclear0.h"
#include "res_notclear1.h"
#include "res_perfect0.h"
#include "res_perfect1.h"
#include "res_great0.h"
#include "res_great1.h"
#include "res_standard0.h"
#include "res_standard1.h"
#include "res_missxtake0.h"
#include "res_missxtake1.h"
#include "res_header.h"

#include "song_list.h"

#include "menu.h"
#include "audio.h"
#include "database.h"
#include "game.h"
#include "video.h"

static const char a[] = {' ', '>'};

static const std::string ends[] =
{
    "_easy.dsc",
    "_normal.dsc",
    "_hard.dsc",
    "_extreme.dsc",
    "_extreme_1.dsc"
};

static uint16_t *menuGfx[10];
static uint16_t *resultGfx[12];
static int resultGfxCount = 0;

static uint16_t *allocResultGfx(const unsigned int *bitmap, size_t bitmapLen, SpriteSize size)
{
    if (resultGfxCount >= 12)
        return nullptr;
    uint16_t *gfx = initObjBitmap(&oamSub, bitmap, bitmapLen, size);
    if (gfx)
        resultGfx[resultGfxCount++] = gfx;
    return gfx;
}

static void freeResultGfx()
{
    for (int i = 0; i < resultGfxCount; i++)
    {
        if (resultGfx[i])
            oamFreeGfx(&oamSub, resultGfx[i]);
        resultGfx[i] = nullptr;
    }
    resultGfxCount = 0;
}

static std::vector<std::string> charts[5];
static size_t difficulty = 1;
static size_t selection = 0;
static int lagConfigMs = 0;

static int bg = 0;

static void sortSongs()
{
    // Toggle between alphabetical and difficulty level sorting
    static bool mode = false;
    mode = !mode;

    // Sort the songs in each difficulty tab
    for (int i = 0; i < 5; i++)
    {
        sort(charts[i].begin(), charts[i].end(), [i](std::string &a, std::string &b)
        {
            uint8_t diffA = (songData[std::stoi(a)].difficulty >> (i * 5)) & 0x1F;
            uint8_t diffB = (songData[std::stoi(b)].difficulty >> (i * 5)) & 0x1F;

            // Sort alphabetically in alphabetical mode, or as a fallback if difficulties match
            if (mode || diffA == diffB)
            {
                const char *nameA = songData[std::stoi(a)].name;
                const char *nameB = songData[std::stoi(b)].name;
                size_t lenA = strlen(nameA);
                size_t lenB = strlen(nameB);
                size_t j = 0, k = 0;

                // Define a table of custom character priorities for sorting
                // Letter cases are equal, and numbers come after letters
                static uint8_t prios[0x80] =
                {
                     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, // 0x00-0x0F
                     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, // 0x10-0x1F
                     0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0,  0, // 0x20-0x2F
                    28, 29, 30, 31, 32, 33, 34, 35, 36, 37,  0,  0,  0,  0,  0,  0, // 0x30-0x3F
                     0,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15, 16, // 0x40-0x4F
                    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,  0,  0,  0,  0,  0, // 0x50-0x5F
                     0,  2,  3,  4,  5,  6,  7,  8,  9, 10, 11, 12, 13, 14, 15, 16, // 0x60-0x6F
                    17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27,  0,  0,  0,  0,  0, // 0x70-0x7F
                };

                // Guard against empty song names
                if (lenA == 0 || lenB == 0)
                    return lenA < lenB;

                // Ignore leading characters that aren't letters or numbers in the first string
                while (!prios[(uint8_t)nameA[j]])
                    if (++j == lenA)
                        return true;

                // Ignore leading characters that aren't letters or numbers in the second string
                while (!prios[(uint8_t)nameB[k]])
                    if (++k == lenB)
                        return false;

                while (true)
                {
                    // Search the strings until a non-matching priority is found
                    if (prios[(uint8_t)nameA[j]] == prios[(uint8_t)nameB[k]])
                    {
                        if (++j == lenA)
                            return true;
                        if (++k == lenB)
                            return false;
                        continue;
                    }

                    // Sort the songs based on the first non-matching character priority
                    return prios[(uint8_t)nameA[j]] < prios[(uint8_t)nameB[k]];
                }
            }

            // Sort the songs based on difficulty level
            return diffA < diffB;
        });
    }
}

static void clearMenuText()
{
    uint16_t *map = BG_MAP_RAM_SUB(16);
    uint16_t blank = (uint16_t)((15 << 12) | ' ');
    for (int i = 0; i < 32 * 24; i++)
        map[i] = blank;
}

static void drawMenuText(int row, int col, uint16_t pal, const char *str)
{
    if (row < 0 || row >= 24)
        return;
    uint16_t *map = BG_MAP_RAM_SUB(16);
    uint16_t base = (uint16_t)(pal << 12);
    for (int i = 0; str[i] && (col + i) < 32; i++)
    {
        uint8_t ch = (uint8_t)str[i];
        if (ch < 32 || ch >= 128)
            ch = ' ';
        map[row * 32 + col + i] = base | ch;
    }
}

static void drawMenuCards(size_t visibleCount, size_t selectedRow)
{
    uint16_t *vram = bgGetGfxPtr(bg);
    if (!vram)
        return;

    // BG3 is 256x256 8bpp (128 uint16_t per line)
    for (int i = 0; i < 128 * 192; i++)
        vram[i] = 0x0000;

    for (size_t row = 0; row < visibleCount; row++)
    {
        uint16_t fill = (row == selectedRow) ? 0x0202 : 0x0101;
        int yStart = 8 + row * 24;
        int yEnd = yStart + 21; // 3px gap between cards
        for (int y = yStart; y < yEnd && y < 192; y++)
        {
            uint16_t *line = vram + y * 128;
            for (int x = 2; x < 126; x++)
                line[x] = fill;
        }
    }
}

extern "C" int nitroListDir(const char *path, void (*cb)(const char *name, void *user), void *user);

static void onDscFile(const char *rawName, void *user)
{
    (void)user;
    std::string name = rawName;
    if (name.length() > 6 && name.substr(0, 3) == "pv_" && name[3] >= '0' && name[3] <= '9' &&
        name[4] >= '0' && name[4] <= '9' && name[5] >= '0' && name[5] <= '9')
    {
        for (int i = 0; i < 5; i++)
        {
            if (name.substr(6) == ends[i])
            {
                charts[i].push_back(name.substr(3, 3));
                break;
            }
        }
    }
}

void menuInit()
{
    // Scan chart files (.dsc) directly from NitroFS FNT
    nitroListDir("nitro:/dsc", onDscFile, nullptr);

    sortSongs();

    // Allocate bitmap data for the menu objects
    menuGfx[0] = initObjBitmap(&oamSub, coolBitmap, coolBitmapLen, SpriteSize_32x8);
    menuGfx[1] = initObjBitmap(&oamSub, fineBitmap, fineBitmapLen, SpriteSize_32x8);
    menuGfx[2] = initObjBitmap(&oamSub, safeBitmap, safeBitmapLen, SpriteSize_32x8);
    menuGfx[3] = initObjBitmap(&oamSub, sadBitmap,  sadBitmapLen,  SpriteSize_32x8);
    menuGfx[4] = initObjBitmap(&oamSub, missBitmap, missBitmapLen, SpriteSize_32x8);

    // Prepare the song list background (256x256 8bpp at 64KB..128KB, clear of consoleInit)
    bg = bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 4, 0);
    bgSetPriority(bg, 3);
    bgHide(bg);
    bgUpdate();
}

extern "C" void nitroPrintDebug();

void titleMenu()
{
    oamClear(&oamMain, 0, 0);
    oamClear(&oamSub, 0, 0);
    oamUpdate(&oamMain);
    oamUpdate(&oamSub);
    consoleClear();

    showTitleTop();
    showTitleBottom(true);

    // Bloom preview (pv_004) as title BGM
    std::string bgm = "nitro:/pcm/pv_004.pcm";
    playSong(bgm);

    uint8_t blink = 0;
    bool promptVisible = true;
    uint16_t waitFrames = 0;

    while (true)
    {
        scanKeys();
        uint16_t down = keysDown();
        if (down & KEY_START)
            break;

        // Blink PRESS START: mostly visible, brief white flash (~2 Hz)
        if (++blink >= (promptVisible ? 40 : 20))
        {
            blink = 0;
            promptVisible = !promptVisible;
            showTitleBottom(promptVisible);
        }

        ++waitFrames;
        updateSong();
        swiWaitForVBlank();
    }

    // Mix wait time into RNG so each title exit picks differently
    srand((unsigned)rand() ^ ((unsigned)waitFrames << 8) ^ (unsigned)blink ^ (unsigned)REG_VCOUNT);

    stopSong();

    // Title → song list: random dual-screen load art
    showRandomLoadArt();
    hideLoadArt();

    // Recreate song-list BG3 after title/loadart used the full sub BG bank as 16bpp
    bg = bgInitSub(3, BgType_Bmp8, BgSize_B8_256x256, 4, 0);
    bgSetPriority(bg, 3);
    bgHide(bg);
    bgUpdate();
}

void songList()
{
    // Clear any sprites that were set
    oamClear(&oamSub, 0, 0);
    oamUpdate(&oamSub);

    // Ensure there are files present (Normal difficulty only)
    difficulty = 1;
    showMenuBackground();

    if (charts[difficulty].empty())
    {
        bgHide(bg);
        consoleClear();
        printf("\x1b[36mNo DSC files found.\n");
        printf("\x1b[37mPlace them in 'romfs/dsc'.\n\n");
        nitroPrintDebug();

        // Do nothing since there are no files to show
        while (true)
            swiWaitForVBlank();
    }

    // Miku-themed sub-screen palette
    BG_PALETTE_SUB[0] = ARGB16(1,  2,  5,  7); // Deep dark teal background
    BG_PALETTE_SUB[1] = ARGB16(1,  4, 10, 13); // Unselected song card
    BG_PALETTE_SUB[2] = ARGB16(1,  2, 16, 15); // Selected song card (rich Miku teal, high contrast for white text)

    bgShow(bg);

    uint8_t frames = 1;

    // Show the file browser
    while (true)
    {
        clearMenuText();

        // Calculate the offset to display the files from
        size_t offset = 0;
        if (charts[difficulty].size() > 7)
        {
            if (selection >= charts[difficulty].size() - 4)
                offset = charts[difficulty].size() - 7;
            else if (selection > 2)
                offset = selection - 2;
        }

        // Draw card backgrounds for the visible songs
        size_t visibleCount = std::min(charts[difficulty].size(), 7U);
        drawMenuCards(visibleCount, selection - offset);

        // Display a section of songs and their data around the current selection
        for (size_t i = offset; i < offset + visibleCount; i++)
        {
            SongData &data = songData[std::stoi(charts[difficulty][i])];
            bool selected = (i == selection);
            uint16_t namePal = 15; // Bright white
            uint16_t infoPal = selected ? 15 : 14; // White when selected, bright cyan otherwise
            int row = (i - offset) * 3 + 1;

            char titleBuf[31];
            snprintf(titleBuf, sizeof(titleBuf), "%.30s", data.name);
            drawMenuText(row, 1, namePal, titleBuf);

            char infoBuf[40];
            snprintf(infoBuf, sizeof(infoBuf), "%07lupt  %6.2f%% %s",
                data.scores[difficulty], data.clears[difficulty],
                (const char *[]){ "", "(S)", "(G)", "(E)", "(P)" }[data.ranks[difficulty]]);
            drawMenuText(row + 1, 7, infoPal, infoBuf);
        }

        // Display bottom controls hint
        drawMenuText(23, 1, 14, "[A/Touch]");
        drawMenuText(23, 11, 15, "Play");
        drawMenuText(23, 18, 14, "[Y]");
        drawMenuText(23, 22, 15, "Sort");

        uint16_t down = 0;
        uint16_t held = 0;
        touchPosition touch = {};
        bool touchSelect = false;
        bool touchPlay = false;
        size_t touchedIndex = selection;
        keysDown();

        // Wait for button or touch input
        while (!(down & (KEY_A | KEY_Y | KEY_TOUCH)) && !(held & (KEY_UP | KEY_DOWN)))
        {
            scanKeys();
            down = keysDown();
            held = keysHeld();

            if (down & KEY_TOUCH)
            {
                touchRead(&touch);
                if (touch.py >= 8 && touch.py < 8 + (int)(visibleCount * 24))
                {
                    size_t tapped = offset + (touch.py - 8) / 24;
                    if (tapped < charts[difficulty].size())
                    {
                        if (tapped == selection)
                            touchPlay = true;
                        else
                        {
                            touchedIndex = tapped;
                            touchSelect = true;
                        }
                        break;
                    }
                }
                down &= ~KEY_TOUCH;
            }

            // On the first frame inputs are released, start playing a song preview
            if (!(held & (KEY_UP | KEY_DOWN)) && frames > 0)
            {
                frames = 0;
                if (!charts[difficulty].empty())
                {
                    std::string name = "nitro:/pcm/pv_" + charts[difficulty][selection] + ".pcm";
                    playSong(name);
                }
            }

            updateSong();
            swiWaitForVBlank();
        }

        stopSong();

        if ((down & KEY_A) || touchPlay)
        {
            // Select the current song and close the menu
            if (!charts[difficulty].empty())
            {
                printf("\x1b[39m");
                consoleClear();
                bgHide(bg);
                hideMenuBackground();

                // Song select → gameplay: random dual-screen load art while loading
                showRandomLoadArt();
                break;
            }
        }
        else if (touchSelect)
        {
            selection = touchedIndex;
            frames = 1;
        }
        else if (down & KEY_Y)
        {
            // Change how the songs are sorted
            if (frames++ == 0)
            {
                sortSongs();
                selection = 0;
            }
        }
        else if (held & KEY_UP)
        {
            // Decrement the current selection with wraparound, continuously after 30 frames
            if ((frames > 30 || frames++ == 0) && selection-- == 0)
                selection = charts[difficulty].size() - 1;
        }
        else if (held & KEY_DOWN)
        {
            // Increment the current selection with wraparound, continuously after 30 frames
            if ((frames > 30 || frames++ == 0) && ++selection == charts[difficulty].size())
                selection = 0;
        }
    }

    // Infer names for all the files that might need to be accessed
    std::string dscName = "nitro:/dsc/pv_" + charts[difficulty][selection] + ends[difficulty];
    std::string oggName = "nitro:/ogg/pv_" + charts[difficulty][selection] + ".ogg";
    std::string pcmName = "nitro:/pcm/pv_" + charts[difficulty][selection] + ".pcm";

    // Try to convert the song if it wasn't found
    FILE *song = fopen(pcmName.c_str(), "rb");
    bool retry = (!song && convertSong(oggName, pcmName));
    fclose(song);

    loadChart(dscName, pcmName, difficulty, retry);
    hideLoadArt();
}

void retryMenu(bool pause)
{
    stopSong();
    if (pause)
        pauseVideo();
    else
        stopVideo();
    uint32_t selection = !pause;
    uint8_t frames = 1;

    while (true)
    {
        // Draw the menu items
        if (pause) printf("\x1b[8;10H%cResume Game", a[selection == 0]);
        printf("\x1b[10;13H%cRetry", a[selection == 1]);
        printf("\x1b[12;10H%cLag Config", a[selection == 2]);
        printf((selection == 2) ? "\x1b[12;22H<%05d>" : "\x1b[12;22H       ", lagConfigMs);
        printf("\x1b[14;6H%cReturn to Song List", a[selection == 3]);

        uint16_t down = 0;
        uint16_t held = 0;
        keysDown();

        // Wait for button input
        while (!(down & KEY_A) && !(held & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT)))
        {
            scanKeys();
            down = keysDown();
            held = keysHeld();
            if (!(held & (KEY_UP | KEY_DOWN | KEY_LEFT | KEY_RIGHT)))
                frames = 0;
            swiWaitForVBlank();
        }

        if (down & KEY_A)
        {
            // Handle the selected item
            switch (selection)
            {
                case 0: // Resume Game
                    resumeSong();
                    resumeVideo();
                    break;

                case 2: // Lag Config
                    continue;

                case 3: // Return to Song List
                    stopVideo();
                    songList();
                case 1: // Retry
                    gameReset();
                    break;
            }

            // Return to the game
            consoleClear();
            return;
        }
        else if (held & KEY_UP)
        {
            // Decrement the current selection with wraparound, continuously after 30 frames
            if ((frames > 30 || frames++ == 0) && selection-- == !pause)
                selection = 3;
        }
        else if (held & KEY_DOWN)
        {
            // Increment the current selection with wraparound, continuously after 30 frames
            if ((frames > 30 || frames++ == 0) && ++selection == 4)
                selection = !pause;
        }
        else if (selection == 2 && (held & KEY_LEFT) && ((frames > 30 || frames++ == 0) && lagConfigMs > -1000))
        {
            // Decrement the current lag config, continuously after 30 frames
            setLagConfig(--lagConfigMs);

            // Hide and disable the resume option if lag is adjusted
            if (pause)
            {
                printf("\x1b[8;10H            ");
                pause = false;
            }
        }
        else if (selection == 2 && (held & KEY_RIGHT) && ((frames > 30 || frames++ == 0) && lagConfigMs < 1000))
        {
            // Increment the current lag config, continuously after 30 frames
            setLagConfig(++lagConfigMs);

            // Hide and disable the resume option if lag is adjusted
            if (pause)
            {
                printf("\x1b[8;10H            ");
                pause = false;
            }
        }
    }
}

void resultsScreen(Results *results, bool fail)
{
    stopSong();
    stopVideo();

    // Clear top-screen gameplay leftovers (notes, judgments, combo digits, PV OAM)
    oamClear(&oamMain, 0, 0);
    oamUpdate(&oamMain);

    // Top screen: settlement Miku art (256x192 BGR555)
    showResultsTop();

    // Clear the bottom screen and free any prior result sprites
    freeResultGfx();
    oamClear(&oamSub, 0, 0);
    oamUpdate(&oamSub);
    consoleClear();

    SongData &data = songData[std::stoi(charts[difficulty][selection])];
    // Song title under the RESULTS header (console, centered)
    {
        size_t nameLen = strlen(data.name);
        if (nameLen > 32) nameLen = 32;
        int col = (int)((32 - nameLen) / 2);
        if (col < 1) col = 1;
        printf("\x1b[36m\x1b[3;%dH%.*s\x1b[39m", col, (int)nameLen, data.name);
    }

    static uint8_t percents[5][3] =
    {
        { 30, 65, 80 }, // Easy
        { 50, 75, 85 }, // Normal
        { 60, 80, 90 }, // Hard
        { 70, 85, 95 }, // Extreme
        { 70, 85, 95 }  // Extra Extreme
    };

    // Assign a performance rank (0 fail .. 4 perfect)
    bool cleared;
    uint8_t rank;
    if (results->comboMax == results->total && results->total > 0)
    {
        rank = 4;
        cleared = true;
    }
    else if (fail || results->clear < percents[difficulty][0])
    {
        rank = 0;
        cleared = false;
    }
    else if (results->clear < percents[difficulty][1])
    {
        rank = 1;
        cleared = true;
    }
    else if (results->clear < percents[difficulty][2])
    {
        rank = 2;
        cleared = true;
    }
    else
    {
        rank = 3;
        cleared = true;
    }

    // Hierarchy: header → clear banner → grade → stats → score
    uint16_t *hdr = allocResultGfx(res_headerBitmap, res_headerBitmapLen, SpriteSize_64x32);
    uint16_t *ban0 = nullptr;
    uint16_t *ban1 = nullptr;
    if (cleared)
    {
        ban0 = allocResultGfx(res_clear0Bitmap, res_clear0BitmapLen, SpriteSize_64x32);
        ban1 = allocResultGfx(res_clear1Bitmap, res_clear1BitmapLen, SpriteSize_64x32);
    }
    else
    {
        ban0 = allocResultGfx(res_notclear0Bitmap, res_notclear0BitmapLen, SpriteSize_64x32);
        ban1 = allocResultGfx(res_notclear1Bitmap, res_notclear1BitmapLen, SpriteSize_64x32);
    }

    // Rank label sprites (EXCELLENT has no sheet match — console fallback)
    uint16_t *rank0 = nullptr;
    uint16_t *rank1 = nullptr;
    switch (rank)
    {
        case 4:
            rank0 = allocResultGfx(res_perfect0Bitmap, res_perfect0BitmapLen, SpriteSize_64x32);
            rank1 = allocResultGfx(res_perfect1Bitmap, res_perfect1BitmapLen, SpriteSize_64x32);
            break;
        case 2:
            rank0 = allocResultGfx(res_great0Bitmap, res_great0BitmapLen, SpriteSize_64x32);
            rank1 = allocResultGfx(res_great1Bitmap, res_great1BitmapLen, SpriteSize_64x32);
            break;
        case 1:
            rank0 = allocResultGfx(res_standard0Bitmap, res_standard0BitmapLen, SpriteSize_64x32);
            rank1 = allocResultGfx(res_standard1Bitmap, res_standard1BitmapLen, SpriteSize_64x32);
            break;
        case 0:
            rank0 = allocResultGfx(res_missxtake0Bitmap, res_missxtake0BitmapLen, SpriteSize_64x32);
            rank1 = allocResultGfx(res_missxtake1Bitmap, res_missxtake1BitmapLen, SpriteSize_64x32);
            break;
        default: // EXCELLENT
            printf("\x1b[33m\x1b[8;11HEXCELLENT\x1b[39m");
            break;
    }
    printf("\x1b[8;24H\x1b[36m%5.1f%%\x1b[39m", results->clear);

    // Layout: header → song name → CLEAR → grade → stats → SCORE (no bottom bar art)
    int sid = 0;
    if (hdr)
        oamSet(&oamSub, sid++, 96, -2, 0, 1, SpriteSize_64x32, SpriteColorFormat_Bmp, hdr, -1, false, false, false, false, false);
    if (ban0)
        oamSet(&oamSub, sid++, 64, 36, 0, 1, SpriteSize_64x32, SpriteColorFormat_Bmp, ban0, -1, false, false, false, false, false);
    if (ban1)
        oamSet(&oamSub, sid++, 128, 36, 0, 1, SpriteSize_64x32, SpriteColorFormat_Bmp, ban1, -1, false, false, false, false, false);
    if (rank0)
        oamSet(&oamSub, sid++, 48, 64, 0, 1, SpriteSize_64x32, SpriteColorFormat_Bmp, rank0, -1, false, false, false, false, false);
    if (rank1)
        oamSet(&oamSub, sid++, 112, 64, 0, 1, SpriteSize_64x32, SpriteColorFormat_Bmp, rank1, -1, false, false, false, false, false);

    // Judgment labels (cool / fine / safe / sad / miss)
    const int labelX = 56;
    const int countRow0 = 12;
    for (int i = 0; i < 5; i++)
        oamSet(&oamSub, sid++, labelX, (countRow0 + i) * 8, 0, 1, SpriteSize_32x8, SpriteColorFormat_Bmp,
               menuGfx[i], -1, false, false, false, false, false);
    oamUpdate(&oamSub);

    printf("\x1b[%d;13H%6lu", countRow0 + 0, results->cools);
    printf("\x1b[%d;13H%6lu", countRow0 + 1, results->fines);
    printf("\x1b[%d;13H%6lu", countRow0 + 2, results->safes);
    printf("\x1b[%d;13H%6lu", countRow0 + 3, results->sads);
    printf("\x1b[%d;13H%6lu", countRow0 + 4, results->misses);
    printf("\x1b[18;8HCOMBO %10lu", results->comboMax);

    uint32_t score = results->scoreBase + results->scoreHold + results->scoreSlide;
    printf("\x1b[20;8H\x1b[36mSCORE %10lu\x1b[39m", score);
    printf("\x1b[22;9H\x1b[37mA: CONTINUE\x1b[39m");

    bool update = false;
    if (score > data.scores[difficulty])
        update = true, data.scores[difficulty] = score;
    if (results->clear > data.clears[difficulty])
        update = true, data.clears[difficulty] = results->clear;
    if (rank > data.ranks[difficulty])
        update = true, data.ranks[difficulty] = rank;
    if (update)
        writeScores();

    uint16_t down = 0;
    keysDown();
    while (!(down & KEY_A))
    {
        scanKeys();
        down = keysDown();
        swiWaitForVBlank();
    }

    oamClear(&oamSub, 0, 0);
    oamUpdate(&oamSub);
    freeResultGfx();
    consoleClear();
    hideMenuBackground();
    retryMenu();
}

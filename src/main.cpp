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

#include <fat.h>
#include <filesystem.h>
#include <maxmod9.h>
#include <nds.h>
#include <sys/stat.h>

#include "audio.h"
#include "database.h"
#include "game.h"
#include "menu.h"
#include "video.h"

int main(int argc, char **argv)
{
    defaultExceptionHandler();

    // Setup graphics on the main screen
    videoSetMode(MODE_3_2D);
    vramSetBankA(VRAM_A_MAIN_SPRITE);
    vramSetBankB(VRAM_B_MAIN_BG_0x06000000);
    oamInit(&oamMain, SpriteMapping_Bmp_1D_128, false);
    BG_PALETTE[0] = ARGB16(1, 16, 16, 16);

    // Setup graphics on the sub screen
    videoSetModeSub(MODE_3_2D);
    vramSetBankC(VRAM_C_SUB_BG);
    vramSetBankD(VRAM_D_SUB_SPRITE);
    oamInit(&oamSub, SpriteMapping_Bmp_1D_128, false);
    consoleInit(nullptr, 0, BgType_Text4bpp, BgSize_T_256x256, 16, 0, false, true);
    sysSetBusOwners(true, true);

    if (!nitroFSInit((argc > 0 && argv) ? argv : nullptr))
    {
        printf("nitroFSInit failed!\n");
        while (true)
            swiWaitForVBlank();
    }

    // Initialize maxmod without a soundbank
    mm_ds_system sys = {};
    sys.fifo_channel = FIFO_MAXMOD;
    mmInit(&sys);

    // Initialize the game
    audioInit();
    videoInit();
    databaseInit();
    gameInit();
    menuInit();

    // Run the game
    gameLoop();

    return 0;
}

#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <strings.h>
#include <sys/iosupport.h>
#include <sys/stat.h>
#include <fat.h>
#include <nds.h>

struct NitroFile
{
    uint32_t start;
    uint32_t end;
    uint32_t pos;
};

struct NitroDir
{
    uint32_t entryOffset;
    uint32_t curOffset;
    uint16_t firstFileId;
    uint16_t curFileId;
};

static uint8_t *fntData = nullptr;
static uint32_t fntSize = 0;
static uint32_t *fatData = nullptr;
static uint32_t fatCount = 0;

static FILE *romFile = nullptr;
static uint32_t romFilePos = 0xFFFFFFFFu;

static uint32_t cacheSector = 0xFFFFFFFFu;
static uint32_t cacheBuf[128] __attribute__((aligned(4)));

static void readCardSector(uint32_t sectorOffset, uint32_t *dst128)
{
    // Full-speed (6.7MHz) unencrypted slot-1 512B read without artificial wait delays:
    // CARD_ACTIVATE | CARD_nRESET | CARD_BLK_SIZE(1)
    cardParamCommand(CARD_CMD_DATA_READ, sectorOffset, 0xA1000000u, dst128, 128);
}

static void readCardBytes(uint32_t offset, void *outBuf, size_t len)
{
    if (romFile)
    {
        if (romFilePos != offset)
        {
            fseek(romFile, static_cast<long>(offset), SEEK_SET);
            romFilePos = offset;
        }
        size_t got = fread(outBuf, 1, len, romFile);
        romFilePos += static_cast<uint32_t>(got);
        if (got < len)
            memset(reinterpret_cast<uint8_t *>(outBuf) + got, 0, len - got);
        return;
    }

    uint8_t *dst = reinterpret_cast<uint8_t *>(outBuf);
    while (len > 0)
    {
        uint32_t sector = offset & ~0x1FFu;
        uint32_t inSec = offset & 0x1FFu;
        size_t chunk = 512 - inSec;
        if (chunk > len)
            chunk = len;

        if (inSec == 0 && chunk == 512 && ((reinterpret_cast<uintptr_t>(dst) & 3) == 0))
        {
            readCardSector(sector, reinterpret_cast<uint32_t *>(dst));
        }
        else
        {
            if (sector != cacheSector)
            {
                readCardSector(sector, cacheBuf);
                cacheSector = sector;
            }
            memcpy(dst, reinterpret_cast<uint8_t *>(cacheBuf) + inSec, chunk);
        }

        dst += chunk;
        offset += chunk;
        len -= chunk;
    }
}

static const char *stripPrefix(const char *path)
{
    if (!path) return "";
    const char *colon = strchr(path, ':');
    if (colon) path = colon + 1;
    while (*path == '/') path++;
    return path;
}

static bool getDirHeader(uint16_t dirId, uint32_t &entryOff, uint16_t &firstFileId)
{
    uint16_t idx = dirId & 0x0FFFu;
    uint32_t off = static_cast<uint32_t>(idx) * 8;
    if (off + 8 > fntSize)
        return false;
    memcpy(&entryOff, fntData + off, 4);
    memcpy(&firstFileId, fntData + off + 4, 2);
    return entryOff < fntSize;
}

static bool lookupPath(const char *rawPath, bool &isDir, uint16_t &outId)
{
    const char *p = stripPrefix(rawPath);
    uint16_t curDir = 0xF000;

    if (*p == '\0')
    {
        isDir = true;
        outId = curDir;
        return true;
    }

    char comp[128];
    while (*p)
    {
        size_t len = 0;
        while (*p && *p != '/' && len < sizeof(comp) - 1)
            comp[len++] = *p++;
        comp[len] = '\0';
        while (*p == '/') p++;

        uint32_t entryOff = 0;
        uint16_t fileId = 0;
        if (!getDirHeader(curDir, entryOff, fileId))
            return false;

        bool found = false;
        while (entryOff < fntSize)
        {
            uint8_t typeLen = fntData[entryOff++];
            if (typeLen == 0)
                break;

            bool entryIsDir = (typeLen & 0x80) != 0;
            uint8_t nameLen = typeLen & 0x7F;
            if (entryOff + nameLen > fntSize)
                return false;

            const char *entryName = reinterpret_cast<const char *>(fntData + entryOff);
            entryOff += nameLen;

            uint16_t subDirId = 0;
            if (entryIsDir)
            {
                if (entryOff + 2 > fntSize)
                    return false;
                memcpy(&subDirId, fntData + entryOff, 2);
                entryOff += 2;
            }

            if (nameLen == len && strncasecmp(entryName, comp, len) == 0)
            {
                if (*p == '\0')
                {
                    isDir = entryIsDir;
                    outId = entryIsDir ? subDirId : fileId;
                    return true;
                }
                if (!entryIsDir)
                    return false;
                curDir = subDirId;
                found = true;
                break;
            }

            if (!entryIsDir)
                fileId++;
        }

        if (!found)
            return false;
    }

    return false;
}

static int nitro_open_r(struct _reent *r, void *fileStruct, const char *path, int flags, int mode)
{
    (void)flags;
    (void)mode;
    bool isDir = false;
    uint16_t id = 0;
    if (!lookupPath(path, isDir, id) || isDir || id >= fatCount)
    {
        r->_errno = ENOENT;
        return -1;
    }

    NitroFile *nf = reinterpret_cast<NitroFile *>(fileStruct);
    nf->start = fatData[id * 2 + 0];
    nf->end   = fatData[id * 2 + 1];
    nf->pos   = nf->start;
    return 0;
}

static int nitro_close_r(struct _reent *r, void *fd)
{
    (void)r;
    (void)fd;
    return 0;
}

static ssize_t nitro_read_r(struct _reent *r, void *fd, char *ptr, size_t len)
{
    (void)r;
    NitroFile *nf = reinterpret_cast<NitroFile *>(fd);
    if (nf->pos >= nf->end)
        return 0;
    uint32_t remain = nf->end - nf->pos;
    if (len > remain)
        len = remain;
    if (len > 0)
    {
        readCardBytes(nf->pos, ptr, len);
        nf->pos += len;
    }
    return static_cast<ssize_t>(len);
}

static off_t nitro_seek_r(struct _reent *r, void *fd, off_t pos, int dir)
{
    NitroFile *nf = reinterpret_cast<NitroFile *>(fd);
    int64_t target = 0;
    if (dir == SEEK_SET)
        target = static_cast<int64_t>(nf->start) + pos;
    else if (dir == SEEK_CUR)
        target = static_cast<int64_t>(nf->pos) + pos;
    else if (dir == SEEK_END)
        target = static_cast<int64_t>(nf->end) + pos;
    else
    {
        r->_errno = EINVAL;
        return -1;
    }

    if (target < static_cast<int64_t>(nf->start))
        target = nf->start;
    if (target > static_cast<int64_t>(nf->end))
        target = nf->end;

    nf->pos = static_cast<uint32_t>(target);
    return static_cast<off_t>(nf->pos - nf->start);
}

static int nitro_fstat_r(struct _reent *r, void *fd, struct stat *st)
{
    (void)r;
    NitroFile *nf = reinterpret_cast<NitroFile *>(fd);
    memset(st, 0, sizeof(struct stat));
    st->st_mode = S_IFREG | 0444;
    st->st_size = static_cast<off_t>(nf->end - nf->start);
    return 0;
}

static int nitro_stat_r(struct _reent *r, const char *path, struct stat *st)
{
    bool isDir = false;
    uint16_t id = 0;
    if (!lookupPath(path, isDir, id))
    {
        r->_errno = ENOENT;
        return -1;
    }
    memset(st, 0, sizeof(struct stat));
    if (isDir)
    {
        st->st_mode = S_IFDIR | 0555;
    }
    else
    {
        st->st_mode = S_IFREG | 0444;
        if (id < fatCount)
            st->st_size = static_cast<off_t>(fatData[id * 2 + 1] - fatData[id * 2 + 0]);
    }
    return 0;
}

static DIR_ITER *nitro_diropen_r(struct _reent *r, DIR_ITER *dirState, const char *path)
{
    bool isDir = false;
    uint16_t id = 0;
    if (!lookupPath(path, isDir, id) || !isDir)
    {
        r->_errno = ENOENT;
        return nullptr;
    }

    NitroDir *nd = reinterpret_cast<NitroDir *>(dirState->dirStruct);
    if (!getDirHeader(id, nd->entryOffset, nd->firstFileId))
    {
        r->_errno = ENOENT;
        return nullptr;
    }
    nd->curOffset = nd->entryOffset;
    nd->curFileId = nd->firstFileId;
    return dirState;
}

static int nitro_dirreset_r(struct _reent *r, DIR_ITER *dirState)
{
    (void)r;
    NitroDir *nd = reinterpret_cast<NitroDir *>(dirState->dirStruct);
    nd->curOffset = nd->entryOffset;
    nd->curFileId = nd->firstFileId;
    return 0;
}

static int nitro_dirnext_r(struct _reent *r, DIR_ITER *dirState, char *filename, struct stat *filestat)
{
    NitroDir *nd = reinterpret_cast<NitroDir *>(dirState->dirStruct);
    if (nd->curOffset >= fntSize)
    {
        r->_errno = ENOENT;
        return -1;
    }

    uint8_t typeLen = fntData[nd->curOffset++];
    if (typeLen == 0)
    {
        r->_errno = ENOENT;
        return -1;
    }

    bool isDir = (typeLen & 0x80) != 0;
    uint8_t nameLen = typeLen & 0x7F;
    if (nd->curOffset + nameLen > fntSize)
    {
        r->_errno = ENOENT;
        return -1;
    }

    memcpy(filename, fntData + nd->curOffset, nameLen);
    filename[nameLen] = '\0';
    nd->curOffset += nameLen;

    if (isDir)
    {
        nd->curOffset += 2;
        if (filestat)
        {
            memset(filestat, 0, sizeof(struct stat));
            filestat->st_mode = S_IFDIR | 0555;
        }
    }
    else
    {
        uint16_t fid = nd->curFileId++;
        if (filestat)
        {
            memset(filestat, 0, sizeof(struct stat));
            filestat->st_mode = S_IFREG | 0444;
            if (fid < fatCount)
                filestat->st_size = static_cast<off_t>(fatData[fid * 2 + 1] - fatData[fid * 2 + 0]);
        }
    }

    return 0;
}

static int nitro_dirclose_r(struct _reent *r, DIR_ITER *dirState)
{
    (void)r;
    (void)dirState;
    return 0;
}

static const devoptab_t nitroDevoptab =
{
    "nitro",
    sizeof(NitroFile),
    nitro_open_r,
    nitro_close_r,
    nullptr,
    nitro_read_r,
    nitro_seek_r,
    nitro_fstat_r,
    nitro_stat_r,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    sizeof(NitroDir),
    nitro_diropen_r,
    nitro_dirreset_r,
    nitro_dirnext_r,
    nitro_dirclose_r,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr,
    nullptr
};

extern "C" bool nitroFSInit(char **basepath)
{
    sysSetCardOwner(BUS_OWNER_ARM9);

    uint32_t fntOff = __NDSHeader->filenameOffset;
    uint32_t fntSz  = __NDSHeader->filenameSize;
    uint32_t fatOff = __NDSHeader->fatOffset;
    uint32_t fatSz  = __NDSHeader->fatSize;

    if (fntOff == 0 || fntSz == 0 || fatOff == 0 || fatSz == 0)
        return false;

    if (romFile)
    {
        fclose(romFile);
        romFile = nullptr;
        romFilePos = 0xFFFFFFFFu;
    }

    // On flashcarts (e.g. Wood R4 / DLDI), open the .nds file itself from SD via argv[0]
    if (basepath && basepath[0] && basepath[0][0] != '\0')
    {
        if (fatInitDefault())
        {
            FILE *f = fopen(basepath[0], "rb");
            if (f)
            {
                romFile = f;
                romFilePos = 0;
            }
        }
    }

    delete[] fntData;
    delete[] fatData;
    fntSize = fntSz;
    fntData = new uint8_t[fntSize];
    fatCount = fatSz / 8;
    fatData = new uint32_t[fatCount * 2];
    cacheSector = 0xFFFFFFFFu;

    readCardBytes(fntOff, fntData, fntSize);
    readCardBytes(fatOff, fatData, fatCount * 8);

    return AddDevice(&nitroDevoptab) >= 0;
}

extern "C" void nitroPrintDebug()
{
    printf("FNT:%06lX(%lu) FAT:%06lX(%lu)\n",
        (unsigned long)__NDSHeader->filenameOffset, (unsigned long)fntSize,
        (unsigned long)__NDSHeader->fatOffset, (unsigned long)(fatCount * 8));
    if (fntData && fntSize >= 8)
    {
        printf("F0:%02X%02X%02X%02X %02X%02X%02X%02X\n",
            fntData[0], fntData[1], fntData[2], fntData[3],
            fntData[4], fntData[5], fntData[6], fntData[7]);
    }
    if (fatData && fatCount >= 1)
    {
        printf("A0:%08lX-%08lX\n",
            (unsigned long)fatData[0], (unsigned long)fatData[1]);
    }
}

extern "C" int nitroListDir(const char *path, void (*cb)(const char *name, void *user), void *user)
{
    bool isDir = false;
    uint16_t id = 0;
    if (!lookupPath(path, isDir, id) || !isDir)
        return -1;

    uint32_t entryOff = 0;
    uint16_t firstFileId = 0;
    if (!getDirHeader(id, entryOff, firstFileId))
        return -2;

    int count = 0;
    char nameBuf[128];
    while (entryOff < fntSize)
    {
        uint8_t typeLen = fntData[entryOff++];
        if (typeLen == 0)
            break;

        bool subDir = (typeLen & 0x80) != 0;
        uint8_t nameLen = typeLen & 0x7F;
        if (entryOff + nameLen > fntSize)
            break;

        if (!subDir && nameLen < sizeof(nameBuf))
        {
            memcpy(nameBuf, fntData + entryOff, nameLen);
            nameBuf[nameLen] = '\0';
            cb(nameBuf, user);
            count++;
        }

        entryOff += nameLen;
        if (subDir)
            entryOff += 2;
    }
    return count;
}

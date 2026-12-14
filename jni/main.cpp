#include <mod/amlmod.h>
#include <mod/logger.h>
#include <stdint.h>
#include <stddef.h>

MYMOD(net.custom.exgangzones64, ExGangZones64, 1.0, Custom)
NEEDGAME(com.rockstargames.gtasa)

// Mirrors the real CZoneInfo in libGTASA.so (validated against the GTA-Reversed
// source, VALIDATE_SIZE(CZoneInfo, 0x11)). The byte at +0x0F is a packed bitfield:
//     PopType : 5   (bits 0..4)
//     RadarMode : 2 (bits 5..6)   <- 0 = none, 1 = solid semi-transparent box, 2 = flashing (active war)
//     IsNoCops : 1 (bit 7)
// The byte at +0x10 holds PopRaces in its low 4 bits.
#pragma pack(push, 1)
struct CZoneInfo
{
    uint8_t GangDensity[10];   // 0=Ballas, 1=Grove, 2=Vagos, 3=Rifa, 4=DaNang, 5=Mafia, 6=Triads, 7=Aztecas
    uint8_t DrugDealerCounter; // +0x0A
    uint8_t R;                 // +0x0B (ZoneColor.r)
    uint8_t G;                 // +0x0C (ZoneColor.g)
    uint8_t B;                 // +0x0D (ZoneColor.b)
    uint8_t A;                 // +0x0E (ZoneColor.a / radar alpha)
    uint8_t Flags1;            // +0x0F: PopType:5 | RadarMode:2 | IsNoCops:1
    uint8_t Flags2;            // +0x10: PopRaces:4
};
#pragma pack(pop)
static_assert(sizeof(CZoneInfo) == 0x11, "CZoneInfo must be 17 bytes");

static const uint8_t kRadarMode_Shift = 5;
static const uint8_t kRadarMode_Mask  = 0x60; // bits 5..6

static inline uint8_t GetRadarMode(uint8_t flags1)
{
    return (uint8_t)((flags1 & kRadarMode_Mask) >> kRadarMode_Shift);
}
static inline void SetRadarMode(uint8_t& flags1, uint8_t mode)
{
    flags1 = (uint8_t)((flags1 & ~kRadarMode_Mask) | ((mode & 0x03) << kRadarMode_Shift));
}

static const uint8_t kGangRGB[8][3] = {
    { 200,   0, 200 }, // 0: Ballas (Purple)
    {   0, 200,   0 }, // 1: Grove Street (Green)
    { 220, 200,   0 }, // 2: Los Santos Vagos (Yellow)
    {   0, 120, 255 }, // 3: San Fierro Rifa (Blue)
    { 210, 160,  80 }, // 4: Da Nang Boys (Tan/Gold)
    { 165, 165, 180 }, // 5: Italian Mafia (Grey)
    { 215,  40,  40 }, // 6: Mountain Cloud Triads (Red)
    {   0, 215, 235 }, // 7: Varrios Los Aztecas (Cyan)
};

// eRadarSprite values for the gang territory blip icons (radar_gangB..radar_gangG).
enum
{
    kRadarSprite_GangB = 58, // Varrios Los Aztecas
    kRadarSprite_GangP = 59, // Ballas
    kRadarSprite_GangY = 60, // Los Santos Vagos / Da Nang Boys
    kRadarSprite_GangN = 61, // San Fierro Rifa
    kRadarSprite_GangG = 62, // Grove Street Families
};

static const int kGangSpriteIds[] = {
    23, // radar_LocoSyndicate
    25, // radar_mafiaCasino
    43, // radar_triads
    44, // radar_triadsCasino
    46, // radar_WOOZIE
    kRadarSprite_GangB,
    kRadarSprite_GangP,
    kRadarSprite_GangY,
    kRadarSprite_GangN,
    kRadarSprite_GangG,
};

typedef const uint8_t* (*GetBlipName_t)(int);
static GetBlipName_t pGetBlipName = nullptr;

static inline bool SpriteHasBlipName(int s)
{
    return s >= 3 && s <= 63 && s != 4 && s != 56;
}

static bool ContainsGangKeyword(const char* text, size_t maxLen)
{
    if (!text || !text[0]) return false;
    static const char* kWords[] = {
        "radar_gang", "ballas", "grove", "families", "vagos", "rifa",
        "triad", "mafia", "aztec", "danang", "da nang", "loco",
        "syndicate", "varrio", "woozie"
    };
    for (size_t i = 0; i < maxLen && text[i]; ++i)
    {
        for (const char* w : kWords)
        {
            size_t j = 0;
            for (; w[j]; ++j)
            {
                char c = text[i + j];
                if (!c) break;
                if (c >= 'A' && c <= 'Z') c = (char)(c + 32);
                if (c != w[j]) break;
            }
            if (w[j] == 0) return true;
        }
    }
    return false;
}

static bool EqualsIgnoreCaseN(const char* a, const char* b, size_t n)
{
    if (!a || !b) return false;
    for (size_t i = 0; i < n; ++i)
    {
        char ca = a[i];
        char cb = b[i];
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return false;
        if (ca == 0) return true;
    }
    return true;
}

static bool IsGangSprite(int spriteId)
{
    for (int id : kGangSpriteIds)
    {
        if (spriteId == id) return true;
    }
    if (pGetBlipName && SpriteHasBlipName(spriteId))
    {
        const uint8_t* name = pGetBlipName(spriteId);
        if (name && name[0] && ContainsGangKeyword((const char*)name, 64))
            return true;
    }
    return false;
}

static uintptr_t pGTASA = 0;
static void* hGTASA = nullptr;

static CZoneInfo* ZoneInfoArray = nullptr;
static uint16_t* TotalNumberOfZoneInfos = nullptr;
static bool* pGangWarsActive = nullptr;
static bool g_bInRadarOverlay = false;

static uintptr_t g_RadarBlipSpritesBase = 0;
static uint16_t* g_MapLegendList = nullptr;
static uint16_t* g_MapLegendCounter = nullptr;

static int g_RadarDrawDepth = 0;
static bool g_bRadarSpritesVerified = false;
static bool g_bRwTexNameVerified = false;

// Verifies CSprite2d == 1 pointer (RwTexture*) and RwTexture::name at +0x20 on 64-bit
// using RadarBlipSprites[0..4] (0,1 are NULL; 2..4 are loaded radar textures).
static void EnsureRadarSpritesVerified()
{
    if (g_bRadarSpritesVerified || !g_RadarBlipSpritesBase) return;

    const uintptr_t* arr = (const uintptr_t*)g_RadarBlipSpritesBase;
    if (arr[0] == 0 && arr[1] == 0 && arr[2] != 0 && arr[3] != 0 && arr[4] != 0)
    {
        g_bRadarSpritesVerified = true;
        const char* northName = (const char*)(arr[4] + 4 * sizeof(uintptr_t)); // RwTexture::name (+0x20 on arm64)
        if (EqualsIgnoreCaseN(northName, "radar_north", 12))
        {
            g_bRwTexNameVerified = true;
        }
        logger->Info("RadarBlipSprites verified (texNameVerified=%d, sprite4='%.16s')",
                     (int)g_bRwTexNameVerified, northName ? northName : "");
    }
}

static bool ShouldSuppressSprite2d(uintptr_t self)
{
    if (!self) return false;

    uintptr_t tex = *(const uintptr_t*)self;
    if (!tex) return false; // untextured rect/overlay -> never suppress

    EnsureRadarSpritesVerified();

    if (g_bRadarSpritesVerified)
    {
        uintptr_t end = g_RadarBlipSpritesBase + 64 * sizeof(uintptr_t);
        if (self >= g_RadarBlipSpritesBase && self < end && ((self - g_RadarBlipSpritesBase) % sizeof(uintptr_t)) == 0)
        {
            int spriteId = (int)((self - g_RadarBlipSpritesBase) / sizeof(uintptr_t));
            if (IsGangSprite(spriteId)) return true;
        }

        const uintptr_t* arr = (const uintptr_t*)g_RadarBlipSpritesBase;
        for (int id : kGangSpriteIds)
        {
            if (arr[id] && tex == arr[id]) return true;
        }
    }

    if (g_RadarDrawDepth > 0 && g_bRwTexNameVerified)
    {
        const char* texName = (const char*)(tex + 4 * sizeof(uintptr_t));
        if (ContainsGangKeyword(texName, 32))
            return true;
    }

    return false;
}

static void FilterMapLegendList()
{
    if (!g_MapLegendList || !g_MapLegendCounter) return;
    uint16_t cnt = *g_MapLegendCounter;
    if (cnt == 0 || cnt > 175) return;

    uint16_t writeIdx = 0;
    for (uint16_t i = 0; i < cnt; ++i)
    {
        uint16_t id = g_MapLegendList[i];
        if (!IsGangSprite((int)id))
        {
            g_MapLegendList[writeIdx++] = id;
        }
    }
    *g_MapLegendCounter = writeIdx;
}

static void ApplyExtraGangColors()
{
    if (!ZoneInfoArray || !TotalNumberOfZoneInfos) return;

    uint16_t count = *TotalNumberOfZoneInfos;
    if (count > 2000) count = 2000;

    for (uint16_t i = 0; i < count; ++i)
    {
        CZoneInfo& z = ZoneInfoArray[i];

        if (GetRadarMode(z.Flags1) == 2) continue;

        bool hasExtraGang = false;
        for (int g = 3; g < 8; ++g)
        {
            if (z.GangDensity[g] > 0)
            {
                hasExtraGang = true;
                break;
            }
        }
        if (!hasExtraGang) continue;

        uint32_t totalStrength = 0;
        uint32_t maxStrength = 0;
        uint32_t rSum = 0, gSum = 0, bSum = 0;

        for (int g = 0; g < 8; ++g)
        {
            uint32_t d = z.GangDensity[g];
            if (d == 0) continue;
            totalStrength += d;
            if (d > maxStrength) maxStrength = d;
            rSum += d * kGangRGB[g][0];
            gSum += d * kGangRGB[g][1];
            bSum += d * kGangRGB[g][2];
        }

        if (totalStrength > 0)
        {
            z.R = (uint8_t)(rSum / totalStrength);
            z.G = (uint8_t)(gSum / totalStrength);
            z.B = (uint8_t)(bSum / totalStrength);

            uint32_t alpha = maxStrength * 3;
            if (alpha > 120) alpha = 120;
            if (alpha < 45) alpha = 45;
            z.A = (uint8_t)alpha;

            SetRadarMode(z.Flags1, 1);
        }
    }
}

DECL_HOOKv(FillZonesWithGangColours, bool bAllowGangWars)
{
    FillZonesWithGangColours(bAllowGangWars);
    if (bAllowGangWars || !pGangWarsActive || *pGangWarsActive)
    {
        ApplyExtraGangColors();
    }
}

DECL_HOOKb(CanPlayerStartAGangWarHere, CZoneInfo* zoneInfo)
{
    if (g_bInRadarOverlay && zoneInfo)
    {
        for (int g = 0; g < 8; ++g)
        {
            if (zoneInfo->GangDensity[g] > 0) return true;
        }
    }
    return CanPlayerStartAGangWarHere(zoneInfo);
}

DECL_HOOKv(DrawRadarGangOverlay, bool inMenu)
{
    if (!pGangWarsActive || *pGangWarsActive)
    {
        ApplyExtraGangColors();
    }
    g_bInRadarOverlay = true;
    DrawRadarGangOverlay(inMenu);
    g_bInRadarOverlay = false;
}

// CRadar::DrawRadarSprite(unsigned short, float, float, unsigned char)
DECL_HOOKv(DrawRadarSprite, uint16_t spriteId, float x, float y, uint8_t alpha)
{
    if (IsGangSprite((int)spriteId))
        return;
    DrawRadarSprite(spriteId, x, y, alpha);
}

// CRadar::AddBlipToLegendList(unsigned char, int)
DECL_HOOKv(AddBlipToLegendList, uint8_t noSprite, int blipIndex)
{
    if (!noSprite && IsGangSprite(blipIndex))
        return;
    AddBlipToLegendList(noSprite, blipIndex);
}

// CRadar::DisplayThisBlip(int, signed char)
DECL_HOOKb(DisplayThisBlip, int spriteId, int8_t priority)
{
    if (IsGangSprite(spriteId))
        return false;
    return DisplayThisBlip(spriteId, priority);
}

// CRadar::DrawLegend(int, int, int)
DECL_HOOKv(DrawLegend, int x, int y, int blipType)
{
    if (blipType >= 0 && IsGangSprite(blipType))
        return;
    DrawLegend(x, y, blipType);
}

// CRadar::DrawBlips(float)
DECL_HOOKv(DrawBlips, float radius)
{
    ++g_RadarDrawDepth;
    DrawBlips(radius);
    --g_RadarDrawDepth;
    FilterMapLegendList();
}

// CRadar::DrawMap()
DECL_HOOKv(DrawMap)
{
    ++g_RadarDrawDepth;
    DrawMap();
    --g_RadarDrawDepth;
}

// CRadar::DrawRadarMap()
DECL_HOOKv(DrawRadarMap)
{
    ++g_RadarDrawDepth;
    DrawRadarMap();
    --g_RadarDrawDepth;
}

// CSprite2d::Draw overloads (catches inlined DrawRadarSprite/DrawLegend callers)
DECL_HOOKv(Sprite2d_DrawRect, uintptr_t self, uintptr_t rect, uintptr_t rgba)
{
    if (ShouldSuppressSprite2d(self)) return;
    Sprite2d_DrawRect(self, rect, rgba);
}

DECL_HOOKv(Sprite2d_DrawRect4Col, uintptr_t self, uintptr_t rect, uintptr_t c1, uintptr_t c2, uintptr_t c3, uintptr_t c4)
{
    if (ShouldSuppressSprite2d(self)) return;
    Sprite2d_DrawRect4Col(self, rect, c1, c2, c3, c4);
}

DECL_HOOKv(Sprite2d_DrawRectUV, uintptr_t self, uintptr_t rect, uintptr_t rgba, float u1, float v1, float u2, float v2, float u3, float v3, float u4, float v4)
{
    if (ShouldSuppressSprite2d(self)) return;
    Sprite2d_DrawRectUV(self, rect, rgba, u1, v1, u2, v2, u3, v3, u4, v4);
}

DECL_HOOKv(Sprite2d_DrawQuad, uintptr_t self, float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, uintptr_t rgba)
{
    if (ShouldSuppressSprite2d(self)) return;
    Sprite2d_DrawQuad(self, x1, y1, x2, y2, x3, y3, x4, y4, rgba);
}

ON_MOD_LOAD()
{
    logger->SetTag("ExGangZones64");

    pGTASA = aml->GetLib("libGTASA.so");
    hGTASA = aml->GetLibHandle("libGTASA.so");
    if (!pGTASA || !hGTASA)
    {
        logger->Error("Failed to locate libGTASA.so");
        return;
    }

    ZoneInfoArray = (CZoneInfo*)aml->GetSym(hGTASA, "_ZN9CTheZones13ZoneInfoArrayE");
    TotalNumberOfZoneInfos = (uint16_t*)aml->GetSym(hGTASA, "_ZN9CTheZones22TotalNumberOfZoneInfosE");
    pGangWarsActive = (bool*)aml->GetSym(hGTASA, "_ZN9CGangWars15bGangWarsActiveE");

    uintptr_t fnFill        = (uintptr_t)aml->GetSym(hGTASA, "_ZN9CTheZones24FillZonesWithGangColoursEb");
    uintptr_t fnCanStart    = (uintptr_t)aml->GetSym(hGTASA, "_ZN9CGangWars26CanPlayerStartAGangWarHereEP9CZoneInfo");
    uintptr_t fnDrawOverlay = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar20DrawRadarGangOverlayEb");

    uintptr_t fnDrawSprite = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar15DrawRadarSpriteEtffh");
    if (!fnDrawSprite)
        fnDrawSprite = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar15DrawRadarSpriteE12eRadarSpriteffh");

    uintptr_t fnAddLegend = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar19AddBlipToLegendListEhi");
    if (!fnAddLegend)
        fnAddLegend = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar19AddBlipToLegendListEbi");

    uintptr_t fnDisplayBlip = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar15DisplayThisBlipEia");
    uintptr_t fnDrawLegend  = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar10DrawLegendEiii");

    uintptr_t fnDrawBlips = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar9DrawBlipsEf");
    if (!fnDrawBlips)
        fnDrawBlips = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar9DrawBlipsEv");
    uintptr_t fnDrawMap      = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar7DrawMapEv");
    uintptr_t fnDrawRadarMap = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar12DrawRadarMapEv");

    g_RadarBlipSpritesBase = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar16RadarBlipSpritesE");
    g_MapLegendList        = (uint16_t*)aml->GetSym(hGTASA, "_ZN6CRadar13MapLegendListE");
    g_MapLegendCounter     = (uint16_t*)aml->GetSym(hGTASA, "_ZN6CRadar16MapLegendCounterE");

    uintptr_t fnSprRect     = (uintptr_t)aml->GetSym(hGTASA, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBA");
    uintptr_t fnSprRect4Col = (uintptr_t)aml->GetSym(hGTASA, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBAS3_S3_S3_");
    uintptr_t fnSprRectUV   = (uintptr_t)aml->GetSym(hGTASA, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBAffffffff");
    uintptr_t fnSprQuad     = (uintptr_t)aml->GetSym(hGTASA, "_ZN9CSprite2d4DrawEffffffffRK5CRGBA");

    pGetBlipName = (GetBlipName_t)aml->GetSym(hGTASA, "_ZN6CRadar11GetBlipNameE12eRadarSprite");

    logger->Info("Resolved: arr=%p cnt=%p active=%p fill=%p can=%p draw=%p",
                 ZoneInfoArray, TotalNumberOfZoneInfos, pGangWarsActive,
                 (void*)fnFill, (void*)fnCanStart, (void*)fnDrawOverlay);
    logger->Info("Radar/Sprite: spr=%p leg=%p disp=%p drawleg=%p blips=%p map=%p rmap=%p rbs=%p sRect=%p sUV=%p sQuad=%p",
                 (void*)fnDrawSprite, (void*)fnAddLegend, (void*)fnDisplayBlip, (void*)fnDrawLegend,
                 (void*)fnDrawBlips, (void*)fnDrawMap, (void*)fnDrawRadarMap,
                 (void*)g_RadarBlipSpritesBase, (void*)fnSprRect, (void*)fnSprRectUV, (void*)fnSprQuad);

    if (!ZoneInfoArray || !TotalNumberOfZoneInfos || !fnFill || !fnCanStart || !fnDrawOverlay)
    {
        logger->Error("Missing required symbols in this libGTASA.so build - aborting hooks safely");
        return;
    }

    HOOK(FillZonesWithGangColours, fnFill);
    HOOK(CanPlayerStartAGangWarHere, fnCanStart);
    HOOK(DrawRadarGangOverlay, fnDrawOverlay);

    if (fnDrawSprite)  HOOK(DrawRadarSprite, fnDrawSprite);
    if (fnAddLegend)   HOOK(AddBlipToLegendList, fnAddLegend);
    if (fnDisplayBlip) HOOK(DisplayThisBlip, fnDisplayBlip);
    if (fnDrawLegend)  HOOK(DrawLegend, fnDrawLegend);

    if (fnDrawBlips)    HOOK(DrawBlips, fnDrawBlips);
    if (fnDrawMap)      HOOK(DrawMap, fnDrawMap);
    if (fnDrawRadarMap) HOOK(DrawRadarMap, fnDrawRadarMap);

    if (fnSprRect)     HOOK(Sprite2d_DrawRect, fnSprRect);
    if (fnSprRect4Col) HOOK(Sprite2d_DrawRect4Col, fnSprRect4Col);
    if (fnSprRectUV)   HOOK(Sprite2d_DrawRectUV, fnSprRectUV);
    if (fnSprQuad)     HOOK(Sprite2d_DrawQuad, fnSprQuad);

    logger->Info("ExGangZones64 initialized!");
}

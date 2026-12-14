#include <mod/amlmod.h>
#include <mod/logger.h>
#include <stdint.h>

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

typedef const uint8_t* (*GetBlipName_t)(int);
static GetBlipName_t pGetBlipName = nullptr;

static inline bool SpriteHasBlipName(int s)
{
    return s >= 3 && s <= 63 && s != 4 && s != 56;
}

static bool GangKeywordIn(const uint8_t* text)
{
    if (!text || !text[0]) return false;
    static const char* kWords[] = {
        "ballas", "grove", "families", "vagos", "rifa", "triad",
        "mafia", "aztec", "danang", "da nang", "loco", "syndicate", "varrio"
    };
    for (size_t i = 0; i < 64 && text[i]; ++i)
    {
        for (const char* w : kWords)
        {
            size_t j = 0;
            for (; w[j]; ++j)
            {
                uint8_t c = text[i + j];
                if (!c) break;
                if (c >= 'A' && c <= 'Z') c = (uint8_t)(c + 32);
                if (c != (uint8_t)w[j]) break;
            }
            if (w[j] == 0) return true;
        }
    }
    return false;
}

static bool IsGangSprite(int spriteId)
{
    switch (spriteId)
    {
        case 23: case 25: case 43: case 44: case 46:      // Syndicate, Mafia Casino, Triads, Triads Casino, Woozie
        case kRadarSprite_GangB: case kRadarSprite_GangP: case kRadarSprite_GangY:
        case kRadarSprite_GangN: case kRadarSprite_GangG:  // Gang territory icons (58..62)
            return true;
    }
    if (pGetBlipName && SpriteHasBlipName(spriteId))
    {
        const uint8_t* name = pGetBlipName(spriteId);
        if (name && name[0] && GangKeywordIn(name))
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

// CRadar::DisplayThisBlip(int, signed char) - catches inlined DrawRadarSprite callers
DECL_HOOKb(DisplayThisBlip, int spriteId, int8_t priority)
{
    if (IsGangSprite(spriteId))
        return false;
    return DisplayThisBlip(spriteId, priority);
}

// CRadar::DrawLegend(int, int, int) - extra safeguard for the pause-menu map legend
DECL_HOOKv(DrawLegend, int x, int y, int blipType)
{
    if (blipType >= 0 && IsGangSprite(blipType))
        return;
    DrawLegend(x, y, blipType);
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

    // Mobile libGTASA.so uses (unsigned short, float, float, unsigned char) and (unsigned char, int)
    uintptr_t fnDrawSprite = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar15DrawRadarSpriteEtffh");
    if (!fnDrawSprite)
        fnDrawSprite = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar15DrawRadarSpriteE12eRadarSpriteffh");

    uintptr_t fnAddLegend = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar19AddBlipToLegendListEhi");
    if (!fnAddLegend)
        fnAddLegend = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar19AddBlipToLegendListEbi");

    uintptr_t fnDisplayBlip = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar15DisplayThisBlipEia");
    uintptr_t fnDrawLegend  = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar10DrawLegendEiii");

    pGetBlipName = (GetBlipName_t)aml->GetSym(hGTASA, "_ZN6CRadar11GetBlipNameE12eRadarSprite");

    logger->Info("Resolved: arr=%p cnt=%p active=%p fill=%p can=%p draw=%p sprite=%p legend=%p disp=%p drawleg=%p",
                 ZoneInfoArray, TotalNumberOfZoneInfos, pGangWarsActive,
                 (void*)fnFill, (void*)fnCanStart, (void*)fnDrawOverlay,
                 (void*)fnDrawSprite, (void*)fnAddLegend, (void*)fnDisplayBlip, (void*)fnDrawLegend);

    if (!ZoneInfoArray || !TotalNumberOfZoneInfos || !fnFill || !fnCanStart || !fnDrawOverlay)
    {
        logger->Error("Missing required symbols in this libGTASA.so build - aborting hooks safely");
        return;
    }

    HOOK(FillZonesWithGangColours, fnFill);
    HOOK(CanPlayerStartAGangWarHere, fnCanStart);
    HOOK(DrawRadarGangOverlay, fnDrawOverlay);

    if (fnDrawSprite)
    {
        HOOK(DrawRadarSprite, fnDrawSprite);
        logger->Info("DrawRadarSprite hooked - gang blip icons suppressed");
    }
    if (fnAddLegend)
    {
        HOOK(AddBlipToLegendList, fnAddLegend);
        logger->Info("AddBlipToLegendList hooked - gang legend entries suppressed");
    }
    if (fnDisplayBlip)
    {
        HOOK(DisplayThisBlip, fnDisplayBlip);
        logger->Info("DisplayThisBlip hooked - gang blip visibility suppressed");
    }
    if (fnDrawLegend)
    {
        HOOK(DrawLegend, fnDrawLegend);
        logger->Info("DrawLegend hooked - gang legend rendering suppressed");
    }

    logger->Info("ExGangZones64 initialized!");
}

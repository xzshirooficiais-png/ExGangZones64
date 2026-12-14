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

// --- RadarMode helpers -------------------------------------------------------
// RadarMode occupies bits 5..6 of Flags1. The previous code masked 0x03 (the low
// bits of PopType) instead of 0x60, which corrupted PopType and left RadarMode at
// whatever vanilla FillZonesWithGangColours had set it to. Vanilla computes
// RadarMode only from Ballas+Grove+Vagos density, so any zone that has *only* an
// extra gang ended up with RadarMode == 0 -> CRadar::DrawRadarGangOverlay skipped
// it (`if (!info->RadarMode ...) continue;`) and no box was ever drawn. Using the
// correct mask makes the extra-gang zones actually render.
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
// Vanilla assigns one of these sprites to the gang-war attack blip in
// CGangWars::StartDefensiveGangWar, and CRadar::DrawRadarSprite both draws the icon
// on the radar/map and adds a named row ("LG_58".."LG_62") to the bottom-left map
// legend. Suppressing them makes gang zones show ONLY as semi-transparent territory
// boxes - no blip icon, no legend entry.
enum
{
    kRadarSprite_GangB = 58, // Ballas
    kRadarSprite_GangP = 59,
    kRadarSprite_GangY = 60, // Vagos / Da Nang Boys
    kRadarSprite_GangN = 61,
    kRadarSprite_GangG = 62, // Grove Street
};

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

        // Preserve flashing war-target zones (RadarMode == 2) - vanilla blinks them
        // during an active gang war, so leave them untouched.
        if (GetRadarMode(z.Flags1) == 2) continue;

        // Only touch zones that have at least one "extra" gang (Rifa..Aztecas);
        // vanilla FillZonesWithGangColours already handles Ballas/Grove/Vagos-only zones.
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

        // Weighted-average blend of every gang present, so a contested zone shows a
        // mix of the contesting gangs' colors rather than only the strongest one.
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

            // Semi-transparent: scales with the strongest gang's density, clamped to a
            // subtle 45..120 range so the territory box stays soft over the map.
            uint32_t alpha = maxStrength * 3;
            if (alpha > 120) alpha = 120;
            if (alpha < 45) alpha = 45;
            z.A = (uint8_t)alpha;

            SetRadarMode(z.Flags1, 1); // RadarMode = 1 -> solid semi-transparent box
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

// CRadar::DrawRadarSprite draws a single blip icon onto the radar/map AND registers
// it in the map legend (it calls AddBlipToLegendList internally). Skipping the gang
// sprites (58..62) therefore removes BOTH the gang blip icon on the radar and the
// "gang name + icon" row in the bottom-left map legend. Other blips (School,
// Ammu-Nation, Safehouse, ...) are unaffected, and the territory boxes from
// DrawRadarGangOverlay still render normally.
DECL_HOOKv(DrawRadarSprite, int spriteId, float x, float y, unsigned char alpha)
{
    if (spriteId >= kRadarSprite_GangB && spriteId <= kRadarSprite_GangG)
        return; // gang territory sprite -> suppress icon + legend entry
    DrawRadarSprite(spriteId, x, y, alpha);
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

    uintptr_t fnFill = (uintptr_t)aml->GetSym(hGTASA, "_ZN9CTheZones24FillZonesWithGangColoursEb");
    uintptr_t fnCanStart = (uintptr_t)aml->GetSym(hGTASA, "_ZN9CGangWars26CanPlayerStartAGangWarHereEP9CZoneInfo");
    uintptr_t fnDrawOverlay = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar20DrawRadarGangOverlayEb");
    // Optional: suppresses gang blip icons + legend entries. Resolved by exact mangled
    // name (CRadar::DrawRadarSprite(eRadarSprite, float, float, unsigned char)). If this
    // build strips the symbol, the boxes still work; only icon suppression is skipped.
    uintptr_t fnDrawSprite = (uintptr_t)aml->GetSym(hGTASA, "_ZN6CRadar15DrawRadarSpriteE12eRadarSpriteffh");

    logger->Info("Resolved: arr=%p cnt=%p active=%p fill=%p can=%p draw=%p sprite=%p",
                 ZoneInfoArray, TotalNumberOfZoneInfos, pGangWarsActive,
                 (void*)fnFill, (void*)fnCanStart, (void*)fnDrawOverlay, (void*)fnDrawSprite);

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
        logger->Info("DrawRadarSprite hooked - gang blip icons & legend entries suppressed");
    }
    else
    {
        logger->Info("DrawRadarSprite symbol not found - gang icons will NOT be suppressed in this build");
    }
    logger->Info("ExGangZones64 initialized!");
}

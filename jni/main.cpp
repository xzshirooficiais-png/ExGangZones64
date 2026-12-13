#include <mod/amlmod.h>
#include <mod/logger.h>
#include <stdint.h>

MYMOD(net.custom.exgangzones64, ExGangZones64, 1.0, Custom)
NEEDGAME(com.rockstargames.gtasa)

#pragma pack(push, 1)
struct CZoneInfo
{
    uint8_t GangDensity[10];   // 0=Ballas, 1=Grove, 2=Vagos, 3=Rifa, 4=DaNang, 5=Mafia, 6=Triads, 7=Aztecas
    uint8_t DrugDealerCounter; // +0x0A
    uint8_t R;                 // +0x0B
    uint8_t G;                 // +0x0C
    uint8_t B;                 // +0x0D
    uint8_t A;                 // +0x0E (RadarAlpha)
    uint8_t Flags1;            // +0x0F (bits 0..1 = RadarMode: 0=none, 1=solid, 2=flashing)
    uint8_t Flags2;            // +0x10
};
#pragma pack(pop)
static_assert(sizeof(CZoneInfo) == 0x11, "CZoneInfo must be 17 bytes");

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

        // Do not overwrite a flashing zone during an active gang war
        if ((z.Flags1 & 0x03) == 2) continue;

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

            z.Flags1 = (uint8_t)((z.Flags1 & ~0x03) | 1); // RadarMode = 1 (semi-transparent box)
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

    logger->Info("Resolved: arr=%p cnt=%p active=%p fill=%p can=%p draw=%p",
                 ZoneInfoArray, TotalNumberOfZoneInfos, pGangWarsActive,
                 (void*)fnFill, (void*)fnCanStart, (void*)fnDrawOverlay);

    if (!ZoneInfoArray || !TotalNumberOfZoneInfos || !fnFill || !fnCanStart || !fnDrawOverlay)
    {
        logger->Error("Missing required symbols in this libGTASA.so build - aborting hooks safely");
        return;
    }

    HOOK(FillZonesWithGangColours, fnFill);
    HOOK(CanPlayerStartAGangWarHere, fnCanStart);
    HOOK(DrawRadarGangOverlay, fnDrawOverlay);
    logger->Info("ExGangZones64 initialized!");
}

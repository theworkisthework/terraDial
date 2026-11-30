#include "settings.h"
#include <Preferences.h>
#include <string.h>
#include "jog_config.h"

// secrets.h is optional and gitignored. Without it the build ships with
// no network baked in: an empty SSID brings the panel up unconfigured and
// the Wi-Fi is picked on-device (Settings > Wi-Fi > scan). A secrets.h
// only needs to define whichever of these it wants to override.
#if __has_include("secrets.h")
#include "secrets.h"
#endif
#ifndef WIFI_SSID
#define WIFI_SSID ""
#endif
#ifndef WIFI_PASS
#define WIFI_PASS ""
#endif
#ifndef FLUIDNC_HOST
#define FLUIDNC_HOST "terrapen"
#endif
#ifndef TERRAPIXEL_HOST
#define TERRAPIXEL_HOST "terrapen-leds"
#endif

namespace
{
    Preferences prefs;
    AppSettings settings;

    void copyToBuf(char *dest, size_t destSize, const String &s)
    {
        strncpy(dest, s.c_str(), destSize - 1);
        dest[destSize - 1] = '\0';
    }
}

namespace Config
{
    void begin()
    {
        // Deliberately still "terratouch" after the rename to terraDial:
        // this is the NVS namespace every saved setting lives under, and
        // changing it would orphan them all -- including the Wi-Fi network
        // set up on-device, stranding a panel that has no keyboard. An
        // invisible internal key is a cheap price for that not happening.
        prefs.begin("terratouch", false);

        copyToBuf(settings.fluidNcHost, sizeof(settings.fluidNcHost), prefs.getString("fncHost", FLUIDNC_HOST));
        settings.terraPixelEnabled = prefs.getBool("tpEnabled", false);
        copyToBuf(settings.terraPixelHost, sizeof(settings.terraPixelHost), prefs.getString("tpHost", TERRAPIXEL_HOST));
        settings.sleepTimeoutSec = prefs.getUShort("sleepSec", 300); // 5 min
        settings.backlightBrightnessPct = prefs.getUChar("blBright", 100);
        settings.sleepLedBrightnessPct = prefs.getUChar("sleepLed", 50);
        settings.ringBrightnessPct = prefs.getUChar("ringBright", 60);
        settings.showIdleLogo = prefs.getBool("idleLogo", true);
        settings.invertMenuRotation = prefs.getBool("invMenuRot", false);
        settings.spiroInJobs = prefs.getBool("spiroJobs", true);
        // "theme" replaced the light/dark "lightTheme" switch; a panel that
        // only has the old key keeps the theme it was on.
        settings.theme = prefs.getUChar("theme", prefs.getBool("lightTheme", false) ? 1 : 0);
        if (settings.theme > 2) settings.theme = 0;
        settings.spiroHome = prefs.getBool("spiroHome", true);
        settings.meshPoints = prefs.getUChar("meshPts", 3);
        if (settings.meshPoints < MESH_POINTS_MIN || settings.meshPoints > MESH_POINTS_MAX) settings.meshPoints = 3;
        settings.bedWidthMm = prefs.getUShort("bedW", 594);
        settings.bedHeightMm = prefs.getUShort("bedH", 420);
        settings.bedCentreOrigin = prefs.getBool("bedCentre", false);
        settings.penStrobeMin = prefs.getUChar("penStrobe", 2);
        if (settings.penStrobeMin < 1 || settings.penStrobeMin > 30) settings.penStrobeMin = 2;
        settings.penRemindMin = prefs.getUChar("penRemind", 5);
        if (settings.penRemindMin < 1 || settings.penRemindMin > 60) settings.penRemindMin = 5;
        copyToBuf(settings.penUpCmd, sizeof(settings.penUpCmd), prefs.getString("penUpCmd", PEN_UP_CMD));
        copyToBuf(settings.penDownCmd, sizeof(settings.penDownCmd), prefs.getString("penDownCmd", PEN_DOWN_CMD));
        copyToBuf(settings.wifiSsid, sizeof(settings.wifiSsid), prefs.getString("wifiSsid", WIFI_SSID));
        copyToBuf(settings.wifiPass, sizeof(settings.wifiPass), prefs.getString("wifiPass", WIFI_PASS));
    }

    AppSettings &get() { return settings; }

    void save()
    {
        prefs.putString("fncHost", settings.fluidNcHost);
        prefs.putBool("tpEnabled", settings.terraPixelEnabled);
        prefs.putString("tpHost", settings.terraPixelHost);
        prefs.putUShort("sleepSec", settings.sleepTimeoutSec);
        prefs.putUChar("blBright", settings.backlightBrightnessPct);
        prefs.putUChar("sleepLed", settings.sleepLedBrightnessPct);
        prefs.putUChar("ringBright", settings.ringBrightnessPct);
        prefs.putBool("idleLogo", settings.showIdleLogo);
        prefs.putBool("invMenuRot", settings.invertMenuRotation);
        prefs.putBool("spiroJobs", settings.spiroInJobs);
        prefs.putUChar("theme", settings.theme);
        prefs.putBool("spiroHome", settings.spiroHome);
        prefs.putUChar("meshPts", settings.meshPoints);
        prefs.putUShort("bedW", settings.bedWidthMm);
        prefs.putUShort("bedH", settings.bedHeightMm);
        prefs.putBool("bedCentre", settings.bedCentreOrigin);
        prefs.putUChar("penStrobe", settings.penStrobeMin);
        prefs.putUChar("penRemind", settings.penRemindMin);
        prefs.putString("penUpCmd", settings.penUpCmd);
        prefs.putString("penDownCmd", settings.penDownCmd);
        prefs.putString("wifiSsid", settings.wifiSsid);
        prefs.putString("wifiPass", settings.wifiPass);
    }
}

#pragma once

#include <stdint.h>

// Runtime-editable settings, backed by NVS (Preferences, same pattern
// terraPixel already uses). Everything here is loaded once at boot
// (falling back to the compile-time defaults from secrets.h / jog_config.h
// the first time) and saved back to NVS whenever the Settings screen
// changes it. WiFi credentials now live here too (seeded from secrets.h on
// first boot) so the on-device Settings Wi-Fi card can edit them -- see
// net/wifi_manager.h for how a change here gets applied.
struct AppSettings
{
    char fluidNcHost[32];
    // terraPixel rail lights are an optional extra, off unless switched on
    // in Settings > Machine. Off, nothing talks to terraPixel and the dial
    // has no Lights item. The host keeps its default either way, so a
    // terraPixel on its default name just works once switched on.
    bool terraPixelEnabled;
    char terraPixelHost[32];
    // Idle seconds before the panel sleeps (backlight off). 0 = never.
    // Replaced an older "dim the backlight" timeout -- see
    // display/screen_sleep.h for why a real sleep mode earns its place.
    uint16_t sleepTimeoutSec;
    uint8_t backlightBrightnessPct; // 10-100, the "awake" backlight level
    // LED ring brightness while asleep: the ring keeps showing machine state
    // across the room once the screen is dark.
    uint8_t sleepLedBrightnessPct;
    // LED ring brightness while awake. Lived on the Lights screen, unsaved,
    // until Lights became optional (terraPixel) -- it's the panel's own
    // ring, so it belongs with the display settings regardless.
    uint8_t ringBrightnessPct;
    // Show the terraPen mark after a shorter spell of inactivity, before the
    // panel sleeps proper (see display/ui_brand.h).
    bool showIdleLogo;
    // Flips which way the menu rings step relative to knob rotation.
    // Purely a menu-navigation preference -- jogging always follows the
    // physical direction of the knob, since that maps to real machine
    // movement and inverting it would be a safety hazard.
    bool invertMenuRotation;
    // Sent as-is by the Pen screen (see PEN_UP_CMD in jog_config.h). Swapped
    // wholesale for a machine whose pen lifts the other way, rather than
    // flipping a sign somewhere -- the commands stay what the user typed.
    // The spirograph's entry at the top of the Jobs list. Off moves it to
    // Settings > About instead, for anyone who'd rather Jobs held only jobs.
    bool spiroInJobs;
    // Colour theme: 0 Dark, 1 Light (terraForge's two), 2 terraPen -- see
    // Palette::Theme in palette.h. Read once at boot, so changing it in
    // Settings reboots the panel.
    uint8_t theme;
    // Whether a spirograph plot homes ($H) before and after drawing. Off for
    // a machine with no end stops: the plot then draws in work coordinates
    // from wherever the user has set zero.
    bool spiroHome;
    // Bed mesh calibration (Settings > Machine > Bed mesh, display/
    // ui_bedmesh.h). Points per side of the probing grid -- the grid
    // density -- and the bed it spans, in the work coordinates jobs use.
    // Defaults match terraForge's terraPen profile (594 x 420, origin
    // bottom-left), so the mesh lines up with its jobs out of the box.
    uint8_t meshPoints;      // MESH_POINTS_MIN..MESH_POINTS_MAX per side
    uint16_t bedWidthMm;
    uint16_t bedHeightMm;
    bool bedCentreOrigin;    // X0 Y0 in the middle of the bed, not a corner
    // Commissioning plot (Settings > Machine > Commissioning, display/
    // ui_commission.h): how long a pen-change prompt strobes the ring
    // before dropping to a slow pulse, and how often after that it strobes
    // again briefly as a reminder. Minutes.
    uint8_t penStrobeMin;
    uint8_t penRemindMin;
    char penUpCmd[48];
    char penDownCmd[48];
    char wifiSsid[33];
    char wifiPass[64];
};

static const uint8_t MESH_POINTS_MIN = 2;
static const uint8_t MESH_POINTS_MAX = 5;

namespace Config
{
    void begin();
    AppSettings &get();
    void save();
}

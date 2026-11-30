#include <Arduino.h>
#include <lvgl.h>
#include "pins.h"
#include "version.h"
#include "ui_scale.h"
#include "config/settings.h"
#include "palette.h"
#include "display/lgfx_config.h"
#include "display/ui_nav.h"
#include "display/ui_dial.h"
#include "display/ui_jog.h"
#include "display/ui_files.h"
#include "display/ui_lights.h"
#include "display/ui_settings.h"
#include "display/ui_job_progress.h"
#include "display/ui_park.h"
#include "display/ui_bedmesh.h"
#include "display/ui_commission.h"
#include "display/screen_sleep.h"
#include "display/ui_brand.h"
#include "display/demo_badge.h"
#include "display/demo_tour.h"
#include "input/encoder.h"
#include "input/haptics.h"
#include "input/mic.h"
#include "display/ui_spiro.h"
#include "led/panel_ring.h"
#include "net/demo_mode.h"
#include "power/battery.h"
#include "net/fluidnc_client.h"
#include "net/terrapixel_client.h"
#include "net/wifi_manager.h"
#include "net/ota_updater.h"
#include <CST816D.h>
#include <WiFi.h>

// ---- terraDial: round-screen control panel for terraPen ----
// See the project plan for the staged build order; this file wires
// together display/touch/encoder/LEDs, the FluidNC + terraPixel clients,
// and the backlight idle timeout. Which board it's wiring is pins.h's
// business.

static LGFX gfx;
static CST816D touch(PIN_TOUCH_SDA, PIN_TOUCH_SCL, PIN_TOUCH_RST, PIN_TOUCH_INT);

// LVGL runs at the panel's own resolution. The screens are designed on a
// 240px grid and scale themselves to it -- see include/ui_scale.h.
static const uint32_t SCREEN_W = PANEL_RES;
static const uint32_t SCREEN_H = PANEL_RES;

// "Full" is whatever the user set on the Settings > Display brightness
// slider, not a fixed 100.
static uint8_t backlightFullPct() { return Config::get().backlightBrightnessPct; }
static const uint32_t STATUS_UI_REFRESH_MS = 150; // back to the original value -- chasing lower latency here was adding background redraw/network load the ESP32 didn't have to spare

static lv_disp_draw_buf_t drawBuf;
static lv_color_t *lvBuf0 = nullptr;
static lv_color_t *lvBuf1 = nullptr;

#if BOARD_PANEL_EVEN_WINDOWS
// Widen every area LVGL redraws to even pixel boundaries. Waveshare's own
// driver rounds to even for this ST77916 glass, and an odd window is the
// classic way to get a one-pixel shear on these QSPI panels.
static void roundArea(lv_disp_drv_t *, lv_area_t *area)
{
    area->x1 &= ~1;
    area->y1 &= ~1;
    area->x2 |= 1;
    area->y2 |= 1;
}
#endif

static void dispFlush(lv_disp_drv_t *disp, const lv_area_t *area, lv_color_t *colorP)
{
    // pushImageDMA() returns as soon as the transfer is QUEUED, not when the
    // pixels have landed. The previous version signalled lv_disp_flush_ready()
    // straight afterwards, so LVGL was free to start rendering the next frame
    // into a buffer the DMA engine was still reading -- which is exactly what
    // fast scrolling looked like: torn, half-updated frames.
    //
    // startWrite/endWrite brackets the transfer and endWrite() waits for DMA
    // to drain, so the buffer is genuinely free by the time we report done.
    uint32_t w = area->x2 - area->x1 + 1;
    uint32_t h = area->y2 - area->y1 + 1;
    gfx.startWrite();
    gfx.setAddrWindow(area->x1, area->y1, w, h);
    //
    // It also has to be ONE writePixels() per area: LovyanGFX's ST77916
    // driver starts every writePixels() with a fresh RAMWR, which puts the
    // panel's write pointer back at the window's top-left. Split into rows,
    // each row overwrote the first and the rest of the window kept stale
    // panel RAM -- vertical streaks, flecked with white.
    gfx.writePixels((lgfx::rgb565_t *)&colorP->full, w * h);
    gfx.endWrite();
    lv_disp_flush_ready(disp);
}

// The CST816D driver reports raw touch coordinates in the panel's native
// (unrotated) frame -- we read it directly rather than through LGFX's own
// touch abstraction, so WE have to apply the same rotation as
// gfx.setRotation(DISPLAY_ROTATION) or taps land in the wrong place versus
// what's visually displayed.
static void rotateTouchCoords(uint16_t &x, uint16_t &y)
{
#if DISPLAY_ROTATION == 1
    uint16_t nx = PANEL_RES - 1 - y;
    uint16_t ny = x;
    x = nx;
    y = ny;
#elif DISPLAY_ROTATION == 2
    x = PANEL_RES - 1 - x;
    y = PANEL_RES - 1 - y;
#elif DISPLAY_ROTATION == 3
    // Confirmed on hardware: the straightforward 90deg transform here
    // landed taps exactly 180deg opposite the wedge that was actually
    // tapped (e.g. tapping "Stop" opened "Pen", exactly across the dial) --
    // this is that transform with the 180deg error already cancelled out,
    // not a generic "rotation 3" formula.
    uint16_t nx = PANEL_RES - 1 - y;
    uint16_t ny = x;
    x = nx;
    y = ny;
#endif
    // DISPLAY_ROTATION == 0: no transform needed.
}

static void touchpadRead(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    // Held for the whole duration of a press that merely woke the panel, so
    // LVGL never sees it. Without the latch only the first read would be
    // swallowed and the rest of the same press would land on whatever
    // happened to be under the finger.
    static bool swallowUntilRelease = false;

    uint16_t x, y;
    uint8_t gesture;
    bool touched = touch.getTouch(&x, &y, &gesture);
    if (!touched)
    {
        swallowUntilRelease = false;
        data->state = LV_INDEV_STATE_REL;
        return;
    }

    DemoTour::noteRealInput(); // a hand on the glass ends a demo tour
    if (ScreenSleep::noteInputAndWake()) swallowUntilRelease = true;
    if (swallowUntilRelease)
    {
        data->state = LV_INDEV_STATE_REL;
        return;
    }

    // The controller can report a pixel or two past the panel's edge;
    // clamp before rotating, where it would wrap around via the unsigned
    // subtraction.
    if (x >= PANEL_RES) x = PANEL_RES - 1;
    if (y >= PANEL_RES) y = PANEL_RES - 1;
    rotateTouchCoords(x, y);
    data->state = LV_INDEV_STATE_PR;
    data->point.x = x;
    data->point.y = y;
}

// Must happen before touch/display init: this panel gates its
// display/backlight power rail behind these two GPIOs (see pins.h).
// Without this, the backlight never lights regardless of the PWM
// value written to PIN_LCD_BACKLIGHT.
static void initPowerRails()
{
#if BOARD_HAS_POWER_RAILS
    pinMode(PIN_POWER_RAIL_1, OUTPUT);
    digitalWrite(PIN_POWER_RAIL_1, HIGH);
    pinMode(PIN_POWER_RAIL_2, OUTPUT);
    digitalWrite(PIN_POWER_RAIL_2, HIGH);

    pinMode(PIN_POWER_LED, OUTPUT);
    digitalWrite(PIN_POWER_LED, LOW);
#endif
}

static void initTouchAndDisplay()
{
    touch.begin();
    Serial.println("touch.begin() done");

    gfx.init();
    gfx.setRotation(DISPLAY_ROTATION);
    gfx.initDMA();
    gfx.startWrite();
    gfx.fillScreen(TFT_BLACK);
    // Balance the startWrite above. It used to be left dangling, which the
    // old dispFlush() compensated for by calling endWrite() on entry -- with
    // dispFlush now bracketing its own transfers, an unmatched count here
    // would leave every frame's endWrite() one level short of actually
    // waiting for DMA.
    gfx.endWrite();

    lv_init();

    size_t bufSize = sizeof(lv_color_t) * SCREEN_W * SCREEN_H;
    lvBuf0 = (lv_color_t *)heap_caps_malloc(bufSize, MALLOC_CAP_SPIRAM);
    lvBuf1 = (lv_color_t *)heap_caps_malloc(bufSize, MALLOC_CAP_SPIRAM);
    if (!lvBuf0 || !lvBuf1)
    {
        Serial.println("Failed to allocate LVGL draw buffers from PSRAM!");
    }
    lv_disp_draw_buf_init(&drawBuf, lvBuf0, lvBuf1, SCREEN_W * SCREEN_H);

    static lv_disp_drv_t dispDrv;
    lv_disp_drv_init(&dispDrv);
    dispDrv.hor_res = SCREEN_W;
    dispDrv.ver_res = SCREEN_H;
    dispDrv.flush_cb = dispFlush;
#if BOARD_PANEL_EVEN_WINDOWS
    dispDrv.rounder_cb = roundArea;
#endif
    dispDrv.draw_buf = &drawBuf;
    lv_disp_drv_register(&dispDrv);

    static lv_indev_drv_t indevDrv;
    lv_indev_drv_init(&indevDrv);
    indevDrv.type = LV_INDEV_TYPE_POINTER;
    indevDrv.read_cb = touchpadRead;
    // How far a finger may travel during a press before LVGL reclassifies
    // it as a scroll gesture and never emits CLICKED. The 10px default is
    // tuned for phone-sized screens with a stylus-ish touch; on a 240x240
    // round panel a fingertip covers a big fraction of a button and rolls
    // several px on a normal tap, so taps were being silently swallowed as
    // scrolls (felt like "I pressed it and nothing happened"). 30px makes
    // taps far more forgiving.
    //
    // Set here rather than as LV_INDEV_DEF_SCROLL_LIMIT in lv_conf.h: LVGL 8
    // redefines that macro unconditionally in lv_hal_indev.h, so the lv_conf
    // value never reached lv_indev_drv_init() and the driver stayed at 10.
    indevDrv.scroll_limit = px(30); // a fingertip's roll, so it scales with the pixels
    lv_indev_drv_register(&indevDrv);
}

// Everything network-related runs here, on core 0, NOT in loop().
//
// This is the fix for the panel stuttering whenever the plotter was
// connected. All three network paths block for a long time by design:
// MDNS.queryHost() waits up to 1.5-2s, WebSocketsClient's frame reader
// spins until a partially-arrived frame completes, and TerraPixelClient's
// HTTP calls wait up to 1s. Running any of those in loop() stalls
// lv_timer_handler() and the touch driver for exactly that long -- which is
// why input felt fine at boot and then "laggy, then catches up" once
// FluidNC (or an absent terraPixel) was in the picture.
//
// Arduino's loop() runs on core 1, so pinning this to core 0 means a
// blocked socket can no longer delay a redraw or a button press. Commands
// travel UI->network through FluidNCClient's queue; status travels back as
// plain struct reads. Nothing here touches LVGL -- LVGL is single-threaded
// and stays entirely on core 1.
//
// terraPixel is NOT on this task -- see lightsTask below.
static void networkTask(void *)
{
    for (;;)
    {
        WifiManager::update();
        // Demo mode (demo_mode.h) runs without any network, so the client
        // is also updated while it's on -- and while it's still in it, so it
        // notices it being switched off.
        bool ready = WifiManager::isReady();
        bool demo = Demo::isOn() || fluidNC.inDemo();
        if (ready || demo)
        {
            fluidNC.update();

            // A firmware download holds this task for the length of the
            // transfer. It only runs when the About card has actually asked
            // for it, and it refuses outright while the machine is moving
            // (see ota_updater.cpp).
            if (ready) OtaUpdater::update();
        }
        vTaskDelay(pdMS_TO_TICKS(2));
    }
}

// terraPixel gets a task of its own, also on core 0. Its HTTP calls block
// for up to a second each, and an mDNS lookup for a terraPixel that isn't
// on the network blocks for 1.5s every 3s. On networkTask that held up the
// FluidNC queue and socket for as long -- the lights only ran while the
// machine was idle, to spare jobs, but idle is exactly when a pen tap or the
// next jog is sent, so those waited in the queue for up to 1.5s. Here a
// stalled light request delays nothing but the lights, and they needn't
// wait for the machine to stop moving either. With terraPixel switched off
// in Settings, update() returns straight away and nothing is contacted.
static void lightsTask(void *)
{
    for (;;)
    {
        if (WifiManager::isReady() || Demo::isOn() || terraPixel.inDemo())
            terraPixel.update();
        // The lights refresh every 3s and apply settings as they change;
        // 10ms is plenty, and leaves core 0 to networkTask.
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

static void startNetworkTask()
{
    xTaskCreatePinnedToCore(networkTask, "net", 8192, nullptr, 1, nullptr, 0);
    xTaskCreatePinnedToCore(lightsTask, "lights", 8192, nullptr, 1, nullptr, 0);
}

void setup()
{
    Serial.begin(115200);
    delay(300); // give the USB-CDC serial monitor time to attach before the first prints
    Serial.printf("terraDial boot -- firmware %s on %s\n", Version::label(), BOARD_NAME);

    Config::begin();
    Palette::setTheme((Palette::Theme)Config::get().theme); // before any screen is built

    initPowerRails();
    initTouchAndDisplay();
    Haptics::begin(); // after touch: it shares the bus touch.begin() brings up
    Battery::begin();
    Mic::begin();
    jogWheel.begin();

    UiNav::begin();

    panelRing.begin();
    panelRing.setBrightness(Config::get().ringBrightnessPct);
    panelRing.setMode(MachineMode::Boot);

    backlightInit();
    ScreenSleep::begin();
    backlightSet(backlightFullPct()); // backlightInit() defaults to full -- honour the saved level

    fluidNC.initTransport(); // command queue must exist before the UI can enqueue
    WifiManager::begin();
    startNetworkTask();

    // The mark draws itself over the dial while Wi-Fi and FluidNC connect
    // underneath, then clears away; a touch or a turn skips it.
    UiBrand::showSplash(OtaUpdater::takeJustUpdated());

    Serial.println("terraDial stage-2 bring-up ready");
}

// While the screen sleeps, nobody is looking at it, so stop paying for it:
// the backlight is off (screen_sleep.cpp), the on-screen ring stops
// animating, and loop() idles longer between passes (see below).
// A plot carries on regardless.
//
// Two more savings were tried here and taken out again, because a dial that
// went to sleep could come back black and unresponsive until it was
// power-cycled:
//  - dropping the CPU to 80MHz with setCpuFrequencyMhz(). Arduino switches
//    the clock without stopping the other core, which is mid-Wi-Fi on the
//    network task -- not something the S3 promises to survive, least of all
//    with octal PSRAM. A dial wedged like that also stops reading its
//    socket, and FluidNC keeps pushing status reports at it.
//  - putting the ST77916 into its own sleep (SLPIN/SLPOUT). Small gain next
//    to the backlight, and nothing has shown this glass waking from it.
//
// Wi-Fi power-save is handled separately, in updateWifiPowerSave().
static bool lowPower = false;

// Wi-Fi power-saves between beacons only while the screen is asleep AND the
// machine has nothing on. Modem sleep stays associated and the router holds
// traffic for it, so it shouldn't cost the connection -- but a dropped
// connection mid-plot can take the plot with it (FluidNC has been seen to
// fall over when a client reconnects mid-job), so while anything is running
// the radio stays at full power, screen asleep or not. Awake it's always full
// power anyway, for a snappy status stream (wifi_manager.cpp).
static bool wifiSaving = false;

static void updateWifiPowerSave()
{
    const FluidNCStatus &st = fluidNC.status();
    bool busy = st.jobActive || uiSpiroPlotActive() || st.mode == MachineMode::Run ||
                st.mode == MachineMode::Hold || st.mode == MachineMode::Homing;
    bool want = lowPower && !busy;
    if (want == wifiSaving) return;
    wifiSaving = want;
    WiFi.setSleep(want);
}

static void setLowPower(bool on)
{
    lowPower = on;
    if (!on)
    {
        // Anything that changed while the backlight was off was drawn
        // anyway, but repaint the lot -- cheap, and it means waking never
        // shows a half-stale frame.
        lv_obj_invalidate(lv_scr_act());
        lv_obj_invalidate(lv_layer_top());
    }
    Serial.printf("[power] %s\n", on ? "low power (screen asleep)" : "full power");
}

void loop()
{
    if (ScreenSleep::isAsleep() != lowPower) setLowPower(ScreenSleep::isAsleep());
    updateWifiPowerSave();

    lv_timer_handler();
    jogWheel.update();
    Battery::update(); // time-gated to every 2s inside
    DemoTour::update(); // before UiNav, so a scripted input lands this iteration
    uiJobProgressSample(fluidNC.status()); // every report, not every 150ms refresh
    uiSpiroUpdate(); // a running spirograph plot is fed from here, whatever's on screen
    UiNav::update(); // also drives uiLightsUpdate(), but only while Lights is on screen
    DemoBadge::update();

    // WifiManager::update()/fluidNC.update() deliberately absent -- they run
    // on networkTask (core 0) so their blocking calls can't stall the UI.

    uiFilesUpdate();
    uiSettingsUpdate();
    // Unconditional, not gated on the Park screen being visible: the macro
    // takes the length of a homing cycle, and the whole point is that you
    // can walk away to another screen while it runs.
    uiParkUpdate();
    uiBedMeshUpdate(); // same reason: probing outlives a look at another screen
    uiCommissionUpdate(); // and a commissioning run, which also owns the pen-change prompt

    panelRing.setMode(fluidNC.status().mode);
    // FluidNC calls a jog and a plot the same thing (Run); this is the half
    // of the distinction the ring can't work out for itself.
    panelRing.setPlotting(fluidNC.status().jobActive || uiSpiroPlotActive());
    // An on-screen ring with the screen asleep is animating for nobody --
    // and every frame of it is a redraw and a panel write. LEDs stay lit
    // through sleep on purpose, so the CrowPanel's carries on.
    if (!(BOARD_HAS_SCREEN_RING && lowPower)) panelRing.update();

    static uint32_t lastStatusUiUpdate = 0;
    if (millis() - lastStatusUiUpdate > STATUS_UI_REFRESH_MS)
    {
        lastStatusUiUpdate = millis();
        uiDialUpdate(fluidNC.status());
        uiJogUpdate(fluidNC.status());
        uiJobProgressUpdate(fluidNC.status());
    }

    ScreenSleep::update();

    // A finished OTA reboots from here rather than from inside
    // httpUpdate.update(): rebooting on the network task would cut the panel
    // dark mid-frame, with the last thing on screen being a progress bar at
    // 99%. The pause gives LVGL a couple of frames to paint "restarting" so
    // the user sees why the screen went away.
    static uint32_t otaRestartAt = 0;
    if (OtaUpdater::restartPending())
    {
        if (otaRestartAt == 0) otaRestartAt = millis() + 1200;
        else if ((int32_t)(millis() - otaRestartAt) >= 0)
        {
            Serial.println("[ota] restarting into the new firmware");
            Serial.flush();
            ESP.restart();
        }
    }

    // Restored to the original 5ms -- cutting it chasing lower input latency
    // left the WiFi/BT background task (and the I2C touch driver's own
    // timing) too little room on this core, which made things feel
    // laggier, not snappier.
    // Asleep, nothing on screen needs 5ms turns: 20ms still catches a touch
    // or a knob turn to wake it well inside a blink (the knob itself is
    // sampled on its own timer, so no detents are lost either way).
    delay(lowPower ? 20 : 5);
}

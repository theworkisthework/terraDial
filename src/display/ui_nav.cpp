#include <Arduino.h>
#include "ui_nav.h"
#include "ui_scale.h"
#include <lvgl.h>
#include "ui_dial.h"
#include "ui_jog.h"
#include "ui_files.h"
#include "ui_pen.h"
#include "ui_home.h"
#include "ui_lights.h"
#include "ui_settings.h"
#include "ui_job_progress.h"
#include "ui_estop.h"
#include "ui_alarm_clear.h"
#include "ui_park.h"
#include "ui_spiro.h"
#include "ui_asteroids.h"
#include "ui_bedmesh.h"
#include "ui_commission.h"
#include "../input/encoder.h"
#include "radial_keyboard.h"
#include "fancy_qr.h"
#include "screen_sleep.h"
#include "demo_tour.h"
#include "../net/fluidnc_client.h"
#include "../config/settings.h"

namespace
{
    const int SCREEN_COUNT = 15;
    const int DIAL_SCREEN_INDEX = 0;
    const int JOG_SCREEN_INDEX = 1;
    const int FILES_SCREEN_INDEX = 2;
    const int PEN_SCREEN_INDEX = 3;
    const int HOME_SCREEN_INDEX = 4;
    const int LIGHTS_SCREEN_INDEX = 5;
    const int SETTINGS_SCREEN_INDEX = 6;
    const int JOB_PROGRESS_SCREEN_INDEX = 7;
    const int ESTOP_SCREEN_INDEX = 8;
    const int ALARM_CLEAR_SCREEN_INDEX = 9;
    const int PARK_SCREEN_INDEX = 10;
    const int SPIRO_SCREEN_INDEX = 11; // the easter egg -- no dial slot
    const int ASTEROIDS_SCREEN_INDEX = 12; // the other one
    const int BEDMESH_SCREEN_INDEX = 13;   // from Settings > Machine
    const int COMMISSION_SCREEN_INDEX = 14; // likewise

    lv_obj_t *screens[SCREEN_COUNT];
    int currentIndex = DIAL_SCREEN_INDEX;

    // Set by checkAutoNav() when a real SD job auto-navigates to Job
    // Progress; cleared either when the job naturally finishes (see
    // checkAutoNav) or, here, whenever the user manually leaves Job
    // Progress by any other path (e.g. knob long-press back) while it's
    // still true. Without this, backing out of Job Progress mid-job left
    // the flag stuck -- the next unrelated Run->Idle blip from ANYWHERE
    // (e.g. a single pen-up/down jog) then satisfied checkAutoNav's
    // leaving-Run condition and yanked the screen back to Dial before the
    // user could see anything happen, which is what a stuck jog/pen
    // screen "doing nothing" actually was.
    bool jobFlowActive = false;

    void goTo(int index, lv_scr_load_anim_t anim)
    {
        if (currentIndex == index) return;
        Serial.printf("[nav] screen %d -> %d\n", currentIndex, index);
        if (currentIndex == JOB_PROGRESS_SCREEN_INDEX) jobFlowActive = false;
        currentIndex = index;
        lv_scr_load_anim(screens[currentIndex], anim, 120, 0, false); // was 180 -- snappier screen switching

        if (currentIndex == FILES_SCREEN_INDEX) uiFilesSetFocused(true);
        if (currentIndex == LIGHTS_SCREEN_INDEX) uiLightsOnShow();
        if (currentIndex == SPIRO_SCREEN_INDEX) uiSpiroOnShow();
        if (currentIndex == ASTEROIDS_SCREEN_INDEX) uiAsteroidsOnShow();
        if (currentIndex == BEDMESH_SCREEN_INDEX) uiBedMeshOnShow();
        if (currentIndex == COMMISSION_SCREEN_INDEX) uiCommissionOnShow();

        // Walking into Progress on a live job re-arms the flag that the
        // walk *out* cleared, so the job still hands the screen back to the
        // dial when it finishes. Otherwise a mid-run detour to the Lights
        // page permanently disarmed the end-of-job return.
        if (currentIndex == JOB_PROGRESS_SCREEN_INDEX && fluidNC.status().jobActive)
            jobFlowActive = true;
    }

    // Maps a Home ring item index to what opening it does. Order must
    // match ui_dial.cpp's DIAL_ITEMS: Home, Jog, Pen, Jobs, Photo, E-Stop,
    // Lights, Settings.
    //
    // These are positional, so adding or removing an item in DIAL_ITEMS
    // renumbers every case below it. Get that wrong and the dial still
    // works, it just opens the wrong screen -- tapping E-Stop would open
    // something else, which is the single worst version of this mistake.
    void onDialOpen(int cardIndex)
    {
        switch (cardIndex)
        {
            case 0: goTo(HOME_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON); break;
            case 1: goTo(JOG_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON); break;
            case 2: goTo(PEN_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON); break;
            case 3: goTo(FILES_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON); break;
            case 4: goTo(PARK_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON); break;
            case 5: goTo(ESTOP_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON); break;
            case 6: goTo(LIGHTS_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON); break;
            case 7: goTo(SETTINGS_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON); break;
        }
    }

    // Job Progress and Alarm Clear lost their ring slots so the remaining
    // eight items would sit 45 degrees apart instead of 36 -- E-Stop being
    // the one you have to land on while something is going wrong. This is
    // the route back they traded them for: the dial's hub already reports
    // the machine state, so tapping it while that state has a screen opens
    // it. Returning false means "nothing going on", and the hub falls back
    // to opening the selected ring item.
    bool onDialStatusTap()
    {
        const FluidNCStatus &st = fluidNC.status();
        // A commissioning run has its own screen, homes and pen changes
        // included.
        if (uiCommissionActive() && st.mode != MachineMode::Alarm)
        {
            goTo(COMMISSION_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return true;
        }
        if (st.jobActive)
        {
            goTo(JOB_PROGRESS_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return true;
        }
        if (st.mode == MachineMode::Alarm)
        {
            goTo(ALARM_CLEAR_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return true;
        }
        // Moving, but not a job: a homing cycle, or the park macro's travel.
        // Neither has a screen of its own, and the thing you want while one
        // of them goes wrong is the stop -- a homing cycle that misses its
        // switch drives into the end of the axis and keeps pushing. You are
        // already on the dial when both of these run (the Home screen hands
        // you back here after confirming), so the hub is the nearest target
        // on the panel and the biggest.
        if (st.mode == MachineMode::Homing || st.mode == MachineMode::Run)
        {
            goTo(ESTOP_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return true;
        }
        return false;
    }

    // Auto-navigation on machine-state transitions, per the mockup's
    // "intended to appear automatically" (Alarm Clear) and Job Progress
    // being reached by starting a job rather than as a direct dial card.
    //
    // Gated on FluidNCStatus::jobActive (jobFlowActive latch above, not
    // re-read from status() on exit -- see its header comment), not just
    // mode==Run: FluidNC reports "Jog" as a Run state too, so a bare mode
    // check fired this on every single knob-jog tick, yanking the screen
    // to Job Progress and immediately back to Dial regardless of what
    // screen the user was actually on.
    // How long a job has to have looked finished before Job Progress hands
    // the screen back to the dial. One Idle report isn't proof: a single
    // stray one mid-job used to send the screen to the dial, and the next
    // Run report straight back -- a panel flicking between the two that
    // you couldn't hit Pause on.
    const uint32_t JOB_END_SETTLE_MS = 2000;

    void checkAutoNav()
    {
        static MachineMode lastMode = MachineMode::Boot;
        static bool lastJobActive = false;
        static bool ended = false;   // the job looked finished...
        static uint32_t endedAt = 0; // ...at this time

        MachineMode mode = fluidNC.status().mode;
        bool jobActive = fluidNC.status().jobActive;
        bool idle = (mode == MachineMode::Idle || mode == MachineMode::Done);

        if (!idle || !jobFlowActive) ended = false;
        if (ended && millis() - endedAt >= JOB_END_SETTLE_MS)
        {
            ended = false;
            jobFlowActive = false;
            goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
        }

        // A job we didn't start is recognised from the status report's SD:
        // field, which can arrive a report or two after the state flips to
        // Run. Watching only the mode transition would miss those: by the
        // time we knew it was a job, lastMode was already Run and the edge
        // had passed. So a job appearing counts as an edge of its own.
        bool modeChanged = (mode != lastMode);
        bool jobStarted = (jobActive && !lastJobActive);
        lastJobActive = jobActive;
        if (!modeChanged && !jobStarted) return;

        if (mode == MachineMode::Alarm && modeChanged)
        {
            jobFlowActive = false;
            goTo(ALARM_CLEAR_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
        }
        else if (mode == MachineMode::Run && jobActive &&
                 (lastMode != MachineMode::Run || jobStarted))
        {
            // The commissioning plot is followed on its own screen, which
            // also has the summary at the end -- so no Job Progress, and no
            // jobFlowActive to send the screen to the dial when it's over.
            // The run starts from that screen, and the pen-change prompt
            // brings it back itself; a Run after each home or pen change
            // must not yank someone off whatever else they're looking at.
            // Nor a spirograph: it's streamed, not a file, and its own
            // screen shows it drawing. FluidNC 4.1 can still put SD: in the
            // report, and Job Progress then sat at 0%.
            if (!uiCommissionActive() && !uiSpiroPlotActive())
            {
                jobFlowActive = true;
                goTo(JOB_PROGRESS_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            }
        }
        else if (jobFlowActive &&
                 (lastMode == MachineMode::Run || lastMode == MachineMode::Hold) && idle)
        {
            if (!ended) endedAt = millis(); // the dial, if it's still over in JOB_END_SETTLE_MS
            ended = true;
        }
        lastMode = mode;
    }
}

namespace UiNav
{
    void begin()
    {
        screens[DIAL_SCREEN_INDEX] = uiDialCreate();
        screens[JOG_SCREEN_INDEX] = uiJogCreate();
        screens[FILES_SCREEN_INDEX] = uiFilesCreate();
        screens[PEN_SCREEN_INDEX] = uiPenCreate();
        screens[HOME_SCREEN_INDEX] = uiHomeCreate();
        screens[LIGHTS_SCREEN_INDEX] = uiLightsCreate();
        screens[SETTINGS_SCREEN_INDEX] = uiSettingsCreate();
        screens[JOB_PROGRESS_SCREEN_INDEX] = uiJobProgressCreate();
        screens[ESTOP_SCREEN_INDEX] = uiEstopCreate();
        screens[ALARM_CLEAR_SCREEN_INDEX] = uiAlarmClearCreate();
        screens[PARK_SCREEN_INDEX] = uiParkCreate();
        screens[SPIRO_SCREEN_INDEX] = uiSpiroCreate();
        screens[ASTEROIDS_SCREEN_INDEX] = uiAsteroidsCreate();
        screens[BEDMESH_SCREEN_INDEX] = uiBedMeshCreate();
        screens[COMMISSION_SCREEN_INDEX] = uiCommissionCreate();

        uiDialSetHandlers(onDialOpen, onDialStatusTap);

        lv_scr_load(screens[DIAL_SCREEN_INDEX]);

        // No network configured (a fresh public build, or NVS wiped): the
        // panel is useless until it's on Wi-Fi, so go straight to picking
        // one. Deferred to a one-shot timer rather than done here because
        // the scan blocks for seconds and needs the radio in STA mode --
        // at this point in setup() the backlight is still off and
        // WifiManager::begin() hasn't run yet.
        if (Config::get().wifiSsid[0] == '\0')
        {
            lv_timer_t *t = lv_timer_create([](lv_timer_t *) {
                goTo(SETTINGS_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
                uiSettingsOpenWifiSetup();
            }, 300, nullptr);
            lv_timer_set_repeat_count(t, 1);
        }
    }

    void update()
    {
        checkAutoNav();

        // Only meaningful while Lights is visible. It's a cheap cache read
        // now that terraPixel's HTTP lives on the network task -- it used to
        // block here for ~1s every 3 seconds on EVERY screen, worst of all
        // when the controller wasn't on the network at all.
        if (currentIndex == LIGHTS_SCREEN_INDEX) uiLightsUpdate();

        // Same idea: only the alarm screen cares, and only while it's up.
        if (currentIndex == ALARM_CLEAR_SCREEN_INDEX) uiAlarmClearUpdate();
        if (currentIndex == ESTOP_SCREEN_INDEX) uiEstopUpdate();

        int32_t delta = jogWheel.takeRotationDelta();
        ButtonEvent ev = jogWheel.takeButtonEvent();
        if (ev != ButtonEvent::None) Serial.printf("[nav] knob button %d\n", (int)ev);

        // A real hand on the knob ends a demo tour on the spot; with no
        // real input, the tour may supply its next scripted turn or click,
        // which then flows through exactly the same handling below.
        if (delta != 0 || ev != ButtonEvent::None) DemoTour::noteRealInput();
        else DemoTour::takeInput(delta, ev);
        bool scripted = DemoTour::isRunning();

        // Waking the panel must not do anything else. Both events were
        // already consumed by the take*() calls above, so returning here
        // discards them -- the turn or click that lit the screen can't also
        // jog an axis or open a menu.
        if (!scripted && (delta != 0 || ev != ButtonEvent::None))
        {
            if (ScreenSleep::noteInputAndWake()) return;
        }

        // Menu-navigation direction preference (Settings > Display). Applied
        // here so every browsing surface (dial, Jobs, Settings, the radial
        // keyboard) agrees -- but deliberately NOT to the Jog screen below,
        // which passes the raw delta straight through: jog direction maps
        // to real machine motion, so flipping it to suit a menu preference
        // would be a safety trap.
        int32_t menuDelta = Config::get().invertMenuRotation ? -delta : delta;

        // The radial keyboard is modal and owns the knob outright while it's
        // up: rotate spins the ring, click types the key at the top,
        // long-press cancels. Nothing below runs, so no screen can navigate out from
        // under an open text field.
        // A big QR code (About) is up for a phone to read, not to be driven:
        // any turn or click just puts it away.
        if (FancyQr::isOpen())
        {
            if (delta != 0 || ev != ButtonEvent::None) FancyQr::close();
            return;
        }

        if (RadialKeyboard::isOpen())
        {
            if (delta != 0) RadialKeyboard::handleRotate(menuDelta);
            if (ev == ButtonEvent::Click) RadialKeyboard::handleClick();
            else if (ev == ButtonEvent::LongPress) RadialKeyboard::handleLongPress();
            return;
        }


        if (currentIndex == DIAL_SCREEN_INDEX)
        {
            // delta can be more than +-1 if several detents land in one
            // loop iteration -- step the highlight once per detent instead
            // of once per call, or the extras get silently dropped (felt
            // as needing several physical clicks before anything visibly
            // moves).
            for (int32_t i = 0; i < menuDelta; i++) uiDialSelectNext();
            for (int32_t i = 0; i < -menuDelta; i++) uiDialSelectPrev();

            // No LongPress shortcut here anymore -- it used to jump straight
            // to Settings, which read as a stray/unexplained screen change
            // whenever a click was held a little too long (Settings is a
            // normal dial destination like any other; it doesn't need a
            // shortcut, and the surprise wasn't worth it).
            if (ev == ButtonEvent::Click) uiDialOpenSelected();
            return;
        }

        if (currentIndex == JOG_SCREEN_INDEX)
        {
            if (delta != 0) uiJogHandleRotate(delta);
            if (ev == ButtonEvent::Click) uiJogCycleAxis();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        if (currentIndex == FILES_SCREEN_INDEX)
        {
            if (menuDelta != 0) uiFilesHandleRotate(menuDelta);
            if (ev == ButtonEvent::Click) uiFilesHandleSelect();
            else if (ev == ButtonEvent::DoubleClick) uiFilesHandleDoubleClick();
            // Up a folder first, like Settings steps out of a category.
            else if (ev == ButtonEvent::LongPress && !uiFilesHandleBack())
                goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        if (currentIndex == PEN_SCREEN_INDEX)
        {
            if (ev == ButtonEvent::Click) uiPenToggle();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        if (currentIndex == SETTINGS_SCREEN_INDEX)
        {
            if (menuDelta != 0) uiSettingsHandleRotate(menuDelta);
            if (ev == ButtonEvent::Click) uiSettingsHandleClick();
            // Settings is two levels deep (category ring -> that category's
            // controls), so back steps out of an open category first and
            // only leaves the screen once the ring is showing.
            else if (ev == ButtonEvent::LongPress && !uiSettingsHandleBack())
                goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        if (currentIndex == JOB_PROGRESS_SCREEN_INDEX)
        {
            if (ev == ButtonEvent::Click) uiJobProgressTogglePause();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        if (currentIndex == ESTOP_SCREEN_INDEX)
        {
            if (ev == ButtonEvent::Click) uiEstopTrigger();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        if (currentIndex == ALARM_CLEAR_SCREEN_INDEX)
        {
            if (ev == ButtonEvent::Click) uiAlarmClearTrigger();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        // Park is a confirm screen like the ones above -- knob click starts
        // the macro. Backing out does NOT cancel it: the sequence runs from
        // main.cpp's loop precisely so it survives leaving this screen, and
        // half-completing a homing cycle on a back-press would be worse than
        // letting it finish.
        if (currentIndex == PARK_SCREEN_INDEX)
        {
            if (ev == ButtonEvent::Click) uiParkTrigger();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        // Home is a confirm screen like E-Stop/Alarm Clear -- knob click
        // confirms it, per the mockup's "knob click confirms Home/Alarm-clear
        // prompts".
        if (currentIndex == HOME_SCREEN_INDEX)
        {
            if (ev == ButtonEvent::Click) uiHomeTrigger();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        if (currentIndex == LIGHTS_SCREEN_INDEX)
        {
            // The page is taller than the round-safe area, so the knob
            // scrolls it -- matching how it scrolls an open Settings
            // category rather than leaving the knob doing nothing here.
            if (menuDelta != 0) uiLightsHandleRotate(menuDelta);
            if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        // The spirograph: the knob turns the selected gear setting. Raw
        // delta, like Jog -- clockwise makes the number go up whatever the
        // menu direction preference says.
        if (currentIndex == SPIRO_SCREEN_INDEX)
        {
            if (delta != 0) uiSpiroHandleRotate(delta);
            if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        // Bed mesh: the knob moves the pen up and down while probing (raw
        // delta, like Jog -- it's real machine motion) and a click does the
        // screen's main button, so a point is recorded without looking away
        // from the pen. Long press leaves; the run carries on (like Park).
        if (currentIndex == BEDMESH_SCREEN_INDEX)
        {
            if (delta != 0) uiBedMeshHandleRotate(delta);
            if (ev == ButtonEvent::Click) uiBedMeshHandleClick();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        // Commissioning: turning does nothing -- at a pen change the head is
        // parked over the registration marks, and a nudge would spoil what
        // the plot measures. A click does the main button (start, pause, or
        // the two-click resume at a pen change). Long press leaves; the run
        // carries on and the next pen change brings the screen back.
        if (currentIndex == COMMISSION_SCREEN_INDEX)
        {
            uiCommissionHandleRotate(delta);
            if (ev == ButtonEvent::Click) uiCommissionHandleClick();
            else if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
            return;
        }

        // Asteroids: the knob turns the ship, a click fires, and a long
        // press asks before quitting -- the game owns back, so it isn't
        // thrown away by a thumb that held the knob a moment too long.
        if (currentIndex == ASTEROIDS_SCREEN_INDEX)
        {
            if (delta != 0) uiAsteroidsHandleRotate(delta);
            if (ev == ButtonEvent::Click) uiAsteroidsHandleClick();
            else if (ev == ButtonEvent::LongPress) uiAsteroidsHandleLongPress();
            return;
        }

        // Defensive default -- every screen above handles itself, but a new
        // one added without a case still gets the universal back gesture.
        if (ev == ButtonEvent::LongPress) goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
    }

    // Lets any screen's visible on-screen back arrow (ui_screen_shell.cpp's
    // addBackButton()) do the same thing the knob long-press already does,
    // for anyone who finds a long-press less discoverable than a button.
    void goHome()
    {
        goTo(DIAL_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
    }

    void goEstop()
    {
        goTo(ESTOP_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
    }

    void goSpiro()
    {
        goTo(SPIRO_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
    }

    void goBedMesh()
    {
        goTo(BEDMESH_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
    }

    void goCommission()
    {
        goTo(COMMISSION_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
    }

    void goAsteroids()
    {
        goTo(ASTEROIDS_SCREEN_INDEX, LV_SCR_LOAD_ANIM_FADE_ON);
    }

    bool isOnDial() { return currentIndex == DIAL_SCREEN_INDEX; }
}

#include "ui_bedmesh.h"
#include "ui_scale.h"
#include "lucide_icons.h"
#include "palette.h"
#include "ui_nav.h"
#include "ui_pen.h"
#include "ui_park.h"
#include "ui_spiro.h"
#include "ui_commission.h"
#include "ui_screen_shell.h"
#include "jog_config.h"
#include "../config/settings.h"
#include "../net/fluidnc_client.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Ported from terraForge's bed mesh wizard (useBedMeshCalibration.ts), with
// the lessons it learned the hard way kept:
// - Heights are machine Z (MPos), relative to where the pen touched the
//   first point. A work offset can't skew them.
// - Homing leaves the work offset alone, so X0 Y0 is checked against home
//   before anything moves to it: a stale offset could send the gantry into
//   the frame.
// - The first move to a point runs at a feed, not a rapid.
// - Travel height is absolute -- 5 mm above the first touch -- and the pen
//   is never lowered to get there, so lifts can't compound.
// - Points are visited in an S along the rows; they're stored in grid order.
// - A move that changes nothing never reports Run, so a quiet Idle after
//   the move is accepted counts as arrived.
namespace
{
    const int MAX_POINTS = MESH_POINTS_MAX * MESH_POINTS_MAX;
    const float TRAVEL_CLEARANCE_MM = 5.0f;
    const float MOVE_FEED_MM_MIN = 3000.0f;
    // Knob steps while probing: fine, and coarse to get down to the paper.
    const float PROBE_STEPS_MM[2] = {0.1f, 1.0f};
    const float PROBE_FEEDS_MM_MIN[2] = {200.0f, 800.0f};
    // How close home and X0 Y0 have to be to count as the same place.
    const float ORIGIN_TOLERANCE_MM = 1.0f;

    const uint32_t ACK_TIMEOUT_MS = 8000;
    const uint32_t SETTLE_MS = 500;
    const uint32_t QUIET_ARRIVAL_MS = 1500;
    const uint32_t MOVE_TIMEOUT_MS = 120000;
    const uint32_t HOMING_START_TIMEOUT_MS = 10000;
    const uint32_t HOMING_DONE_TIMEOUT_MS = 180000;
    const uint32_t JOG_SETTLE_MS = 250;

    enum class Phase : uint8_t
    {
        Intro,       // nothing started
        Lifting,     // pen-up sent, waiting for it to be accepted and finish
        AwaitHoming, // $H sent, waiting to see Homing
        AwaitHomed,  // homing, waiting for Idle
        OriginCheck, // X0 Y0 isn't at home: asking what to do
        Moving,      // travelling to a point
        Probing,     // at a point, the user bringing the pen down
        Finishing,   // last point recorded, lifting clear
        Review,      // mesh done, not saved
        Saving,      // upload handed to the network task
        Saved,
        Failed,
    };

    Phase phase = Phase::Intro;
    uint32_t phaseAt = 0;
    uint32_t ticket = 0;
    bool sawMotion = false;
    uint32_t lastJogAt = 0;
    int stepIndex = 0;

    // The grid and bed, fixed for a run when it starts.
    int nx = 3, ny = 3;
    float bedW = 594, bedH = 420, xMin = 0, yMin = 0;
    float z[MAX_POINTS];
    int probed = 0;    // points recorded, in probe order
    float upSign = 1;  // +1 when the pen lifts towards +Z
    bool haveDatum = false;
    float datumZ = 0;  // machine Z where the pen touched the first point

    lv_obj_t *bodyLbl = nullptr;
    lv_obj_t *valueLbl = nullptr;
    lv_obj_t *heatMap = nullptr;
    lv_obj_t *stepChip = nullptr;
    lv_obj_t *stepLbl = nullptr;
    lv_obj_t *altChip = nullptr;
    lv_obj_t *altLbl = nullptr;
    lv_obj_t *primaryBtn = nullptr;
    lv_obj_t *primaryLbl = nullptr;

    int count() { return nx * ny; }

    // Probe order k -> grid index (row-major, row 0 at Y min): an S, so the
    // pen never crosses the whole bed between neighbouring points.
    int gridIndex(int k)
    {
        int row = k / nx, col = k % nx;
        if (row & 1) col = nx - 1 - col;
        return row * nx + col;
    }

    float pointX(int gi) { return xMin + (float)(gi % nx) * bedW / (float)(nx - 1); }
    float pointY(int gi) { return yMin + (float)(gi / nx) * bedH / (float)(ny - 1); }

    // The Z word of a pen command, ignoring comments -- terraForge's
    // supportsBedMeshZCompensation() test. A servo pen (M3 S...) has none,
    // and a mesh means nothing to it.
    bool penZ(const char *cmd, float &out)
    {
        for (const char *p = cmd; *p && *p != ';' && *p != '('; p++)
        {
            if (*p != 'Z' && *p != 'z') continue;
            char *end;
            float v = strtof(p + 1, &end);
            if (end != p + 1)
            {
                out = v;
                return true;
            }
        }
        return false;
    }

    bool idleMode(MachineMode m) { return m == MachineMode::Idle || m == MachineMode::Done; }

    bool moving()
    {
        return phase == Phase::Lifting || phase == Phase::AwaitHoming || phase == Phase::AwaitHomed ||
               phase == Phase::Moving || phase == Phase::Finishing;
    }

    void setPhase(Phase p)
    {
        phase = p;
        phaseAt = millis();
    }

    void showChip(lv_obj_t *chip, bool show)
    {
        if (show) lv_obj_clear_flag(chip, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(chip, LV_OBJ_FLAG_HIDDEN);
    }

    void setBody(const char *text, bool alert = false)
    {
        lv_label_set_text(bodyLbl, text);
        lv_obj_set_style_text_color(bodyLbl, alert ? Palette::accent() : Palette::textMuted(), 0);
    }

    void setPrimary(const char *text)
    {
        if (text)
        {
            lv_label_set_text(primaryLbl, text);
            lv_obj_clear_flag(primaryBtn, LV_OBJ_FLAG_HIDDEN);
        }
        else lv_obj_add_flag(primaryBtn, LV_OBJ_FLAG_HIDDEN);
    }

    void setAlt(const char *text)
    {
        if (text) lv_label_set_text(altLbl, text);
        showChip(altChip, text != nullptr);
    }

    void refreshStepChip()
    {
        char buf[16];
        snprintf(buf, sizeof(buf), "Step %.1f", (double)PROBE_STEPS_MM[stepIndex]);
        lv_label_set_text(stepLbl, buf);
    }

    void fail(const char *why)
    {
        setPhase(Phase::Failed);
        setBody(why, true);
        lv_label_set_text(valueLbl, "");
        showChip(heatMap, false);
        showChip(stepChip, false);
        setAlt(nullptr);
        setPrimary("Start again");
    }

    // Everything the user sees is set here from the phase, apart from the
    // live value (uiBedMeshUpdate) and failures (fail()).
    void showPhase()
    {
        char buf[96];
        showChip(heatMap, phase == Phase::Review || phase == Phase::Saving || phase == Phase::Saved);
        showChip(stepChip, phase == Phase::Probing);
        if (phase != Phase::Probing && phase != Phase::Moving) lv_label_set_text(valueLbl, "");

        switch (phase)
        {
            case Phase::Intro:
            {
                const AppSettings &cfg = Config::get();
                snprintf(buf, sizeof(buf), "%d x %d points over %u x %u mm.\nHomes first, pen up.",
                         cfg.meshPoints, cfg.meshPoints, cfg.bedWidthMm, cfg.bedHeightMm);
                setBody(buf);
                setAlt(nullptr);
                setPrimary("Home & start");
                break;
            }
            case Phase::Lifting:
                setBody("Lifting pen...");
                setAlt("Stop");
                setPrimary(nullptr);
                break;
            case Phase::AwaitHoming:
            case Phase::AwaitHomed:
                setBody("Homing...");
                setAlt("Stop");
                setPrimary(nullptr);
                break;
            case Phase::OriginCheck:
            {
                const FluidNCStatus &st = fluidNC.status();
                if (st.haveWco)
                    snprintf(buf, sizeof(buf), "X0 Y0 is %.0f, %.0f mm\nfrom home.",
                             (double)(st.wcoX - st.mposX), (double)(st.wcoY - st.mposY));
                else snprintf(buf, sizeof(buf), "Can't tell where X0 Y0\nis yet.");
                setBody(buf, true);
                setAlt("Keep it");
                setPrimary("Set X0 Y0 here");
                break;
            }
            case Phase::Moving:
                snprintf(buf, sizeof(buf), "Moving to point %d of %d...", probed + 1, count());
                setBody(buf);
                setAlt("Stop");
                setPrimary(nullptr);
                break;
            case Phase::Probing:
                snprintf(buf, sizeof(buf), "Point %d of %d: turn until\nthe pen just touches.", probed + 1,
                         count());
                setBody(buf);
                setAlt("Start over");
                setPrimary(LUCIDE_CHECK " Record");
                refreshStepChip();
                break;
            case Phase::Finishing:
                setBody("Lifting clear...");
                setAlt("Stop");
                setPrimary(nullptr);
                break;
            case Phase::Review:
            case Phase::Saving:
            case Phase::Saved:
            {
                float lo = z[0], hi = z[0];
                for (int i = 1; i < count(); i++)
                {
                    if (z[i] < lo) lo = z[i];
                    if (z[i] > hi) hi = z[i];
                }
                if (phase == Phase::Saved) snprintf(buf, sizeof(buf), "Saved to SD: bedmesh.json\nLoad it in terraForge.");
                else if (phase == Phase::Saving) snprintf(buf, sizeof(buf), "Saving...");
                else snprintf(buf, sizeof(buf), "Range %.2f mm\n(%.2f to %.2f)", (double)(hi - lo), (double)lo, (double)hi);
                setBody(buf);
                setAlt(phase == Phase::Saving ? nullptr : "Start over");
                setPrimary(phase == Phase::Review ? "Save to plotter" : (phase == Phase::Saved ? "Done" : nullptr));
                break;
            }
            case Phase::Failed:
                break; // fail() said why
        }
    }

    // The heat map: one cell per point, bed-shaped, Y min at the bottom,
    // blue for the lowest point through to the accent red for the highest.
    void buildHeatMap()
    {
        lv_obj_clean(heatMap);
        const lv_coord_t maxH = px(44), maxW = px(110);
        lv_coord_t h = maxH, w = (lv_coord_t)(maxH * bedW / bedH);
        if (w > maxW)
        {
            w = maxW;
            h = (lv_coord_t)(maxW * bedH / bedW);
        }
        lv_obj_set_size(heatMap, w, h);
        float lo = z[0], hi = z[0];
        for (int i = 1; i < count(); i++)
        {
            if (z[i] < lo) lo = z[i];
            if (z[i] > hi) hi = z[i];
        }
        lv_coord_t cw = w / nx, ch = h / ny;
        for (int gi = 0; gi < count(); gi++)
        {
            int col = gi % nx, row = gi / nx;
            lv_obj_t *cell = lv_obj_create(heatMap);
            lv_obj_remove_style_all(cell);
            lv_obj_set_size(cell, cw - 1, ch - 1);
            lv_obj_set_pos(cell, col * cw, (ny - 1 - row) * ch);
            float t = hi > lo ? (z[gi] - lo) / (hi - lo) : 0.5f;
            lv_obj_set_style_bg_color(cell, lv_color_mix(Palette::accent(), Palette::accentSecondary(), (lv_opa_t)(255 * t)), 0);
            lv_obj_set_style_bg_opa(cell, LV_OPA_COVER, 0);
            lv_obj_set_style_radius(cell, px(2), 0);
        }
    }

    // FluidNC answers a tracked line; true once accepted, false (having
    // failed the run) if it was refused or lost.
    bool ackGate(bool &accepted)
    {
        accepted = false;
        if (!ticket)
        {
            accepted = true;
            return true;
        }
        switch (fluidNC.ackState(ticket))
        {
            case FluidNCClient::AckState::Ok:
                accepted = true;
                return true;
            case FluidNCClient::AckState::Error:
                fail("The plotter refused\na move.");
                return false;
            case FluidNCClient::AckState::Lost:
                fail("Lost the connection\nmid-move.");
                return false;
            default:
                if (millis() - phaseAt > ACK_TIMEOUT_MS)
                {
                    fail("No reply from\nthe plotter.");
                    return false;
                }
                return true;
        }
    }

    // Lift to travel height if that's up from where the pen is. Never down.
    // Returns the ticket of the lift, or 0 if none was needed.
    uint32_t liftToTravel()
    {
        float cur = fluidNC.status().mposZ;
        if (!haveDatum) return 0; // before the first touch: stay at the start height
        float travel = datumZ + TRAVEL_CLEARANCE_MM * upSign;
        if ((travel - cur) * upSign <= 0.01f) return 0;
        char cmd[48];
        // One line, machine coordinates: G53 is for this line only.
        snprintf(cmd, sizeof(cmd), "G90 G21 G53 G0 Z%.3f", (double)travel);
        return fluidNC.sendGcodeLineTracked(cmd);
    }

    void moveToNext()
    {
        liftToTravel(); // queued ahead of the move; the move's reply follows it
        int gi = gridIndex(probed);
        char cmd[64];
        snprintf(cmd, sizeof(cmd), "G90 G21 G1 X%.3f Y%.3f F%.0f", (double)pointX(gi), (double)pointY(gi),
                 (double)MOVE_FEED_MM_MIN);
        ticket = fluidNC.sendGcodeLineTracked(cmd);
        if (!ticket)
        {
            fail("Couldn't send the move.");
            return;
        }
        sawMotion = false;
        setPhase(Phase::Moving);
        showPhase();
    }

    void beginProbing()
    {
        probed = 0;
        haveDatum = false;
        moveToNext();
    }

    void reset()
    {
        if (moving())
        {
            // terraForge's Stop: feed hold, then soft reset so nothing queued
            // carries on. Leaves FluidNC alarmed; homing again clears it.
            fluidNC.feedHold();
            fluidNC.softReset();
        }
        setPhase(Phase::Intro);
        showPhase();
    }

    void start()
    {
        const FluidNCStatus &st = fluidNC.status();
        if (!st.connected)
        {
            fail("Not connected.");
            return;
        }
        if (st.jobActive || st.mode == MachineMode::Run || st.mode == MachineMode::Hold ||
            st.mode == MachineMode::Homing || uiSpiroPlotActive() || uiParkActive() || uiCommissionActive())
        {
            fail("The machine is busy.");
            return;
        }

        const AppSettings &cfg = Config::get();
        float zUp, zDown;
        if (!penZ(cfg.penUpCmd, zUp) || !penZ(cfg.penDownCmd, zDown) || zUp == zDown)
        {
            fail("Pen commands must\nmove Z (Settings).");
            return;
        }
        upSign = zUp > zDown ? 1.0f : -1.0f;

        nx = ny = cfg.meshPoints;
        bedW = cfg.bedWidthMm;
        bedH = cfg.bedHeightMm;
        xMin = cfg.bedCentreOrigin ? -bedW / 2 : 0;
        yMin = cfg.bedCentreOrigin ? -bedH / 2 : 0;
        if (nx < MESH_POINTS_MIN || nx > MESH_POINTS_MAX || bedW <= 0 || bedH <= 0)
        {
            fail("Check the grid and\nbed size (Settings).");
            return;
        }

        // Pen up before homing drags it across the bed; not when alarmed,
        // which refuses motion (home() unlocks first).
        bool alarmed = st.mode == MachineMode::Alarm;
        ticket = alarmed ? 0 : uiPenLift();
        if (!alarmed && !ticket)
        {
            fail("Couldn't lift the pen.");
            return;
        }
        setPhase(Phase::Lifting);
        showPhase();
    }

    void record()
    {
        const FluidNCStatus &st = fluidNC.status();
        if (!idleMode(st.mode) || millis() - lastJogAt < JOG_SETTLE_MS || !st.havePos)
        {
            setBody("Wait for the pen\nto stop.", true);
            return;
        }
        if (!haveDatum)
        {
            datumZ = st.mposZ;
            haveDatum = true;
        }
        z[gridIndex(probed)] = st.mposZ - datumZ;
        Serial.printf("[bedmesh] point %d (%.1f, %.1f): z %.3f\n", probed + 1,
                      (double)pointX(gridIndex(probed)), (double)pointY(gridIndex(probed)),
                      (double)z[gridIndex(probed)]);
        probed++;
        if (probed < count())
        {
            moveToNext();
            return;
        }
        ticket = liftToTravel();
        sawMotion = false;
        setPhase(Phase::Finishing);
        showPhase();
    }

    // terraForge's BedMesh (src/types/bedMesh.ts), version 1. createdAt is
    // left empty: the dial has no clock. terraForge stamps it on import.
    String meshJson()
    {
        char buf[96];
        String s;
        s.reserve(80 + count() * 48);
        snprintf(buf, sizeof(buf), "{\"version\":1,\"name\":\"terraDial %dx%d\",\"xPoints\":%d,\"yPoints\":%d,", nx, ny,
                 nx, ny);
        s += buf;
        snprintf(buf, sizeof(buf), "\"xMinMM\":%.3f,\"yMinMM\":%.3f,\"widthMM\":%.3f,\"heightMM\":%.3f,\"points\":[",
                 (double)xMin, (double)yMin, (double)bedW, (double)bedH);
        s += buf;
        for (int gi = 0; gi < count(); gi++)
        {
            snprintf(buf, sizeof(buf), "%s{\"x\":%.3f,\"y\":%.3f,\"z\":%.3f}", gi ? "," : "", (double)pointX(gi),
                     (double)pointY(gi), (double)z[gi]);
            s += buf;
        }
        s += "],\"createdAt\":\"\"}";
        return s;
    }

    void save()
    {
        if (!fluidNC.requestSdUpload("bedmesh.json", meshJson()))
        {
            setBody("Busy saving -- try\nagain in a moment.", true);
            return;
        }
        setPhase(Phase::Saving);
        showPhase();
    }

    void primary()
    {
        switch (phase)
        {
            case Phase::Intro:
            case Phase::Failed:
                start();
                break;
            case Phase::OriginCheck:
            {
                // Work X0 Y0 = here, which is home.
                ticket = fluidNC.sendGcodeLineTracked("G10 L20 P0 X0 Y0");
                if (!ticket) fail("Couldn't set X0 Y0.");
                else beginProbing();
                break;
            }
            case Phase::Probing:
                record();
                break;
            case Phase::Review:
                save();
                break;
            case Phase::Saved:
                setPhase(Phase::Intro);
                showPhase();
                UiNav::goHome();
                break;
            default:
                break;
        }
    }

    void alt()
    {
        if (phase == Phase::OriginCheck) beginProbing(); // keep X0 Y0 where it is
        else reset();
    }

    void primaryCb(lv_event_t *e) { (void)e; primary(); }
    void altCb(lv_event_t *e) { (void)e; alt(); }
    void stepCb(lv_event_t *e)
    {
        (void)e;
        stepIndex = 1 - stepIndex;
        refreshStepChip();
    }

    lv_obj_t *makeChip(lv_obj_t *parent, lv_event_cb_t cb, lv_obj_t **outLbl)
    {
        lv_obj_t *chip = lv_obj_create(parent);
        lv_obj_set_size(chip, LV_SIZE_CONTENT, px(24));
        lv_obj_set_style_radius(chip, px(12), 0);
        lv_obj_set_style_border_width(chip, 0, 0);
        lv_obj_set_style_pad_hor(chip, px(10), 0);
        lv_obj_set_style_pad_ver(chip, 0, 0);
        lv_obj_set_style_bg_color(chip, Palette::bgSecondary(), 0);
        lv_obj_set_style_bg_color(chip, Palette::accent(), LV_STATE_PRESSED);
        lv_obj_clear_flag(chip, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_ext_click_area(chip, px(6));
        lv_obj_add_event_cb(chip, cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *lbl = lv_label_create(chip);
        lv_obj_set_style_text_font(lbl, &UI_FONT_12, 0);
        lv_obj_set_style_text_color(lbl, Palette::text(), 0);
        lv_obj_center(lbl);
        *outLbl = lbl;
        return chip;
    }
}

lv_obj_t *uiBedMeshCreate()
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, Palette::bgApp(), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *titleLbl = lv_label_create(scr);
    lv_label_set_text(titleLbl, "Bed mesh");
    lv_obj_set_style_text_font(titleLbl, &UI_FONT_16, 0);
    lv_obj_set_style_text_color(titleLbl, Palette::text(), 0);
    lv_obj_align(titleLbl, LV_ALIGN_CENTER, 0, px(-86));

    bodyLbl = lv_label_create(scr);
    lv_label_set_long_mode(bodyLbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(bodyLbl, px(170));
    lv_obj_set_style_text_align(bodyLbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(bodyLbl, &UI_FONT_12, 0);
    lv_obj_align(bodyLbl, LV_ALIGN_CENTER, 0, px(-56));

    valueLbl = lv_label_create(scr);
    lv_label_set_text(valueLbl, "");
    lv_obj_set_style_text_font(valueLbl, &UI_FONT_32, 0);
    lv_obj_set_style_text_color(valueLbl, Palette::text(), 0);
    lv_obj_align(valueLbl, LV_ALIGN_CENTER, 0, px(-14));

    heatMap = lv_obj_create(scr);
    lv_obj_remove_style_all(heatMap);
    lv_obj_clear_flag(heatMap, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(heatMap, LV_ALIGN_CENTER, 0, px(-14));
    lv_obj_add_flag(heatMap, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *chipRow = lv_obj_create(scr);
    lv_obj_remove_style_all(chipRow);
    lv_obj_set_size(chipRow, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(chipRow, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(chipRow, px(6), 0);
    lv_obj_clear_flag(chipRow, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(chipRow, LV_ALIGN_CENTER, 0, px(16));
    stepChip = makeChip(chipRow, stepCb, &stepLbl);
    altChip = makeChip(chipRow, altCb, &altLbl);

    primaryBtn = lv_btn_create(scr);
    lv_obj_set_size(primaryBtn, px(150), px(32));
    lv_obj_set_style_bg_color(primaryBtn, Palette::accent(), 0);
    lv_obj_set_style_bg_color(primaryBtn, Palette::accentHover(), LV_STATE_PRESSED);
    lv_obj_set_style_radius(primaryBtn, px(16), 0);
    lv_obj_set_style_shadow_width(primaryBtn, 0, 0);
    lv_obj_align(primaryBtn, LV_ALIGN_BOTTOM_MID, 0, px(-58));
    lv_obj_add_event_cb(primaryBtn, primaryCb, LV_EVENT_CLICKED, NULL);
    primaryLbl = lv_label_create(primaryBtn);
    lv_obj_set_style_text_font(primaryLbl, &UI_ICONS_14, 0); // icon + word
    lv_obj_set_style_text_color(primaryLbl, Palette::accentFg(), 0);
    lv_obj_center(primaryLbl);

    addBackButton(scr);
    // This screen homes the machine and moves it around the bed.
    addEstopButton(scr);

    showPhase();
    return scr;
}

void uiBedMeshOnShow()
{
    // Settings may have changed the grid or bed since the intro was drawn.
    if (phase == Phase::Intro) showPhase();
}

bool uiBedMeshActive() { return phase != Phase::Intro && phase != Phase::Failed && phase != Phase::Saved && phase != Phase::Review; }

void uiBedMeshHandleRotate(int32_t delta)
{
    if (phase != Phase::Probing || delta == 0) return;
    fluidNC.jog('Z', PROBE_STEPS_MM[stepIndex] * delta, PROBE_FEEDS_MM_MIN[stepIndex]);
    lastJogAt = millis();
}

void uiBedMeshHandleClick() { primary(); }

void uiBedMeshUpdate()
{
    if (!bodyLbl) return;
    const FluidNCStatus &st = fluidNC.status();
    MachineMode mode = st.mode;
    uint32_t elapsed = millis() - phaseAt;
    bool accepted;

    // The live reading while at a point: height relative to the first
    // touch once there is one, plain machine Z before.
    if (phase == Phase::Probing && st.havePos)
    {
        char buf[24];
        if (haveDatum) snprintf(buf, sizeof(buf), "%+.2f", (double)(st.mposZ - datumZ));
        else snprintf(buf, sizeof(buf), "Z %.2f", (double)st.mposZ);
        if (strcmp(lv_label_get_text(valueLbl), buf) != 0) lv_label_set_text(valueLbl, buf);
    }

    if (moving() && !st.connected)
    {
        fail("Lost the connection.");
        return;
    }

    switch (phase)
    {
        case Phase::Lifting:
            if (!ackGate(accepted) || !accepted) break;
            if (elapsed >= SETTLE_MS && (idleMode(mode) || mode == MachineMode::Alarm))
            {
                fluidNC.home();
                setPhase(Phase::AwaitHoming);
                showPhase();
            }
            else if (elapsed >= ACK_TIMEOUT_MS) fail("The pen lift\ndidn't finish.");
            break;

        case Phase::AwaitHoming:
            if (mode == MachineMode::Homing) setPhase(Phase::AwaitHomed);
            else if (elapsed >= HOMING_START_TIMEOUT_MS) fail("Homing didn't start.");
            break;

        case Phase::AwaitHomed:
            if (mode == MachineMode::Alarm) fail("Homing failed.");
            else if (idleMode(mode))
            {
                bool atHome = st.haveWco && fabsf(st.wcoX - st.mposX) < ORIGIN_TOLERANCE_MM &&
                              fabsf(st.wcoY - st.mposY) < ORIGIN_TOLERANCE_MM;
                if (atHome) beginProbing();
                else
                {
                    setPhase(Phase::OriginCheck);
                    showPhase();
                }
            }
            else if (elapsed >= HOMING_DONE_TIMEOUT_MS) fail("Homing timed out.");
            break;

        case Phase::Moving:
        case Phase::Finishing:
            if (!ackGate(accepted) || !accepted) break;
            if (mode == MachineMode::Alarm)
            {
                fail("The plotter alarmed.\nCheck the bed size.");
                break;
            }
            if (mode == MachineMode::Run || mode == MachineMode::Homing) sawMotion = true;
            if (idleMode(mode) && elapsed >= SETTLE_MS && (sawMotion || elapsed >= QUIET_ARRIVAL_MS))
            {
                if (phase == Phase::Moving)
                {
                    lastJogAt = 0;
                    setPhase(Phase::Probing);
                }
                else
                {
                    buildHeatMap();
                    setPhase(Phase::Review);
                }
                showPhase();
            }
            else if (elapsed >= MOVE_TIMEOUT_MS) fail("The move timed out.");
            break;

        case Phase::Saving:
            if (fluidNC.uploadState() == FluidNCClient::UploadState::Ok)
            {
                setPhase(Phase::Saved);
                showPhase();
            }
            else if (fluidNC.uploadState() == FluidNCClient::UploadState::Failed)
            {
                setPhase(Phase::Review);
                showPhase();
                setBody("Couldn't save to SD.\nTry again?", true);
            }
            break;

        default:
            break;
    }
}

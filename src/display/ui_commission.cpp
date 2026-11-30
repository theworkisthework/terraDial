#include "ui_commission.h"
#include "ui_scale.h"
#include "lucide_icons.h"
#include "palette.h"
#include "ui_nav.h"
#include "ui_park.h"
#include "ui_spiro.h"
#include "ui_bedmesh.h"
#include "ui_screen_shell.h"
#include "screen_sleep.h"
#include "../config/settings.h"
#include "../input/haptics.h"
#include "../led/panel_ring.h"
#include "../net/fluidnc_client.h"
#include <ArduinoJson.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// TODO (next step, not built): after the run, enter the vernier readings
// from stations A-D on the knob and save them to SD as JSON for terraForge.

namespace
{
    const char *const GCODE_NAME = "commissioning_full.gcode";
    const char *const GCODE_PATH = "commissioning/commissioning_full.gcode";
    const char *const LIST_URL = "/upload?path=/commissioning";
    const char *const PLAN_URL = "/sd/commissioning/commissioning_plan.json";

    const uint32_t CHECK_TIMEOUT_MS = 20000;
    // A job is over once the machine has sat idle this long. Pen moves and
    // the gap after a home already read as Run (fluidnc_client.cpp's
    // JOB_GAP_MS), so this only has to outlast that.
    const uint32_t END_IDLE_MS = 5000;
    const uint32_t CONFIRM_MS = 5000;   // second click to resume, within this
    const uint32_t STOP_ARM_MS = 3000;  // second tap on Stop, within this
    const uint32_t BURST_MS = 10000;    // a reminder strobe's length
    const uint32_t REFRESH_MS = 150;

    // ---- the plan ----
    const int MAX_EVENTS = 8;
    struct Event
    {
        char name[8];
        bool home; // else a pen change
        char pen[12];
        uint32_t rgb;
        uint32_t startByte, bytes;
    };
    Event events[MAX_EVENTS];
    int eventCount = 0;
    uint32_t planBytes = 0; // the G-code's size, as the plan has it
    uint32_t cardBytes = 0; // ...and as the SD listing has it

    // ---- where things are ----
    enum class Phase : uint8_t
    {
        Checking, // looking for the files on the card
        Missing,  // not there, or couldn't tell
        Ready,    // found: load the first pen and start
        Running,
        Finished, // every stage done
        Ended,    // stopped short: alarm, stop, lost connection
    };
    // Nothing is fetched until the screen is first opened.
    Phase phase = Phase::Missing;
    enum class Check : uint8_t { List, Plan };
    Check checkStep = Check::List;
    bool checkSent = false;
    uint32_t checkAt = 0;
    char reason[96] = "";

    // ---- the run ----
    int cur = -1;          // the event the job is on; -1 before the first
    bool curSeen = false;  // its home has started / its hold has come
    bool tagsSeen = false; // the job's MSG tags are reaching us
    uint32_t tagRead = 0;  // tags consumed, by sequence number
    bool havePenTag = false;
    char tagPen[12] = "";
    uint32_t tagRgb = 0;
    bool homed[MAX_EVENTS];
    float stageFrac = 0; // through the current stage, from SD:<pct>
    MachineMode lastMode = MachineMode::Boot;
    uint32_t runStartedAt = 0, runEndedAt = 0, idleSince = 0;
    bool userPaused = false;
    bool stopSent = false;

    // ---- the pen-change prompt ----
    bool prompt = false;
    int promptEvent = -1;
    uint32_t promptAt = 0;
    bool confirmArmed = false;
    uint32_t armedAt = 0;
    uint32_t lastBurst = 0; // which reminder burst has buzzed
    bool ringOwned = false; // we set the ring's attention, so we clear it

    bool stopArmed = false;
    uint32_t stopArmedAt = 0;
    uint32_t lastRefresh = 0;
    // Why Start was refused, shown for a few seconds over the usual line.
    char notice[48] = "";
    uint32_t noticeAt = 0;
    const uint32_t NOTICE_MS = 4000;

    // ---- widgets ----
    lv_obj_t *arcs[MAX_EVENTS];
    lv_obj_t *arcLbls[MAX_EVENTS];
    lv_obj_t *mainCol = nullptr;
    lv_obj_t *titleLbl = nullptr;
    lv_obj_t *bigRow = nullptr;
    lv_obj_t *swatch = nullptr;
    lv_obj_t *bigLbl = nullptr;
    lv_obj_t *bodyLbl = nullptr;
    lv_obj_t *subLbl = nullptr;
    lv_obj_t *primaryBtn = nullptr;
    lv_obj_t *primaryLbl = nullptr;
    lv_obj_t *runBtns = nullptr;
    lv_obj_t *pauseLbl = nullptr;
    lv_obj_t *stopBtn = nullptr;
    lv_obj_t *overlay = nullptr;
    lv_obj_t *penHeadLbl = nullptr;
    lv_obj_t *penSwatch = nullptr;
    lv_obj_t *penLoadLbl = nullptr;
    lv_obj_t *penStepsLbl = nullptr;
    lv_obj_t *penWaitLbl = nullptr;
    lv_obj_t *resumeBtn = nullptr;
    lv_obj_t *resumeLbl = nullptr;

    // ---- helpers ----
    void show(lv_obj_t *o, bool on)
    {
        if (on) lv_obj_clear_flag(o, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(o, LV_OBJ_FLAG_HIDDEN);
    }

    void setText(lv_obj_t *lbl, const char *text)
    {
        if (strcmp(lv_label_get_text(lbl), text) != 0) lv_label_set_text(lbl, text);
    }

    // A pen's colour on this screen: the plan's black is #111111, which on
    // a dark theme is no colour at all, so very dark pens are lifted and
    // very light ones darkened against the background.
    lv_color_t penColour(uint32_t rgb)
    {
        lv_color_t c = lv_color_hex(rgb);
        uint8_t br = lv_color_brightness(c);
        if (!Palette::isLight() && br < 80) return lv_color_mix(lv_color_white(), c, 120);
        if (Palette::isLight() && br > 200) return lv_color_mix(lv_color_black(), c, 100);
        return c;
    }

    void formatTime(char *buf, size_t n, uint32_t ms)
    {
        uint32_t s = ms / 1000;
        if (s >= 3600)
            snprintf(buf, n, "%lu:%02lu:%02lu", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60),
                     (unsigned long)(s % 60));
        else snprintf(buf, n, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
    }

    int nextOf(bool home, int after)
    {
        for (int i = after + 1; i < eventCount; i++)
            if (events[i].home == home) return i;
        return -1;
    }

    int homeCount()
    {
        int n = 0;
        for (int i = 0; i < eventCount; i++) n += events[i].home;
        return n;
    }

    bool idleMode(MachineMode m) { return m == MachineMode::Idle || m == MachineMode::Done; }

    // The pen loaded for event i -- what the prompt asks for at a change.
    const char *penName(int i) { return i >= 0 && i < eventCount ? events[i].pen : "?"; }

    // ---- reading the card ----
    bool parseColour(const char *s, uint32_t &out)
    {
        if (!s || s[0] != '#' || strlen(s) != 7) return false;
        char *end;
        out = strtoul(s + 1, &end, 16);
        return *end == '\0';
    }

    // FluidNC's listing JSON: {"files":[{"name":..,"size":"123"},..],..}.
    // Sizes come as strings.
    bool parseListing(const String &body)
    {
        JsonDocument doc;
        if (deserializeJson(doc, body)) return false;
        for (JsonObject f : doc["files"].as<JsonArray>())
        {
            const char *name = f["name"];
            if (!name || strcmp(name, GCODE_NAME) != 0) continue;
            JsonVariant size = f["size"];
            cardBytes = size.is<const char *>() ? (uint32_t)atol(size.as<const char *>()) : size.as<uint32_t>();
            return true;
        }
        return false;
    }

    bool parsePlan(const String &body)
    {
        JsonDocument doc;
        if (deserializeJson(doc, body)) return false;
        if (doc["version"].as<int>() != 1) return false;
        planBytes = doc["totalBytes"].as<uint32_t>();
        int n = 0;
        for (JsonObject e : doc["events"].as<JsonArray>())
        {
            if (n >= MAX_EVENTS) break;
            Event &ev = events[n];
            const char *name = e["name"] | "?";
            const char *kind = e["kind"] | "";
            const char *pen = e["pen"] | "?";
            strncpy(ev.name, name, sizeof(ev.name) - 1);
            ev.name[sizeof(ev.name) - 1] = '\0';
            strncpy(ev.pen, pen, sizeof(ev.pen) - 1);
            ev.pen[sizeof(ev.pen) - 1] = '\0';
            ev.home = !strcmp(kind, "home");
            if (!ev.home && strcmp(kind, "pen") != 0) return false;
            if (!parseColour(e["colour"] | "", ev.rgb)) ev.rgb = 0x808080;
            ev.startByte = e["startByte"] | 0u;
            ev.bytes = e["bytes"] | 0u;
            n++;
        }
        if (n == 0) return false;
        eventCount = n;
        return true;
    }

    void refresh();
    void layoutArcs();

    void setPhase(Phase p)
    {
        phase = p;
        lastRefresh = 0;
        refresh();
    }

    void missing(const char *why)
    {
        snprintf(reason, sizeof(reason), "%s", why);
        setPhase(Phase::Missing);
    }

    void startCheck()
    {
        checkStep = Check::List;
        checkSent = false;
        checkAt = millis();
        setPhase(Phase::Checking);
    }

    void serviceCheck()
    {
        if (!fluidNC.status().connected)
        {
            missing("Not connected to\nthe plotter.");
            return;
        }
        if (!checkSent)
        {
            checkSent = fluidNC.requestHttpText(checkStep == Check::List ? LIST_URL : PLAN_URL);
            if (checkSent) checkAt = millis();
            return;
        }
        switch (fluidNC.fetchState())
        {
            case FluidNCClient::UploadState::Ok:
            {
                String body;
                if (!fluidNC.takeFetchedText(body)) return;
                if (checkStep == Check::List)
                {
                    if (!parseListing(body))
                    {
                        missing("No commissioning_full.gcode\nin /commissioning.");
                        return;
                    }
                    checkStep = Check::Plan;
                    checkSent = false;
                    return;
                }
                if (!parsePlan(body))
                {
                    missing("commissioning_plan.json\nis missing a stage list.");
                    return;
                }
                layoutArcs();
                setPhase(Phase::Ready);
                return;
            }
            case FluidNCClient::UploadState::Failed:
                missing(checkStep == Check::List ? "No /commissioning folder\non the SD card."
                                                 : "No commissioning_plan.json\nin /commissioning.");
                return;
            default:
                if (millis() - checkAt > CHECK_TIMEOUT_MS) missing("The plotter didn't answer.");
                return;
        }
    }

    // ---- the run ----
    void setRing(PanelRing::Attention a, uint32_t rgb = 0xFFFFFF)
    {
        panelRing.setAttention(a, rgb);
        ringOwned = a != PanelRing::Attention::None;
    }

    void releaseRing()
    {
        if (ringOwned) panelRing.setAttention(PanelRing::Attention::None);
        ringOwned = false;
    }

    void closePrompt()
    {
        if (!prompt) return;
        prompt = false;
        confirmArmed = false;
        ScreenSleep::endAttention();
        Serial.println("[commission] pen change answered");
    }

    void openPrompt(int event)
    {
        prompt = true;
        promptEvent = event;
        promptAt = millis();
        confirmArmed = false;
        lastBurst = 0;
        ScreenSleep::wakeForAttention();
        Haptics::alert();
        UiNav::goCommission();
        Serial.printf("[commission] pen change %s: load %s\n", event >= 0 ? events[event].name : "?",
                      havePenTag ? tagPen : penName(event));
    }

    void advanceTo(int i)
    {
        if (i <= cur || i >= eventCount) return;
        cur = i;
        curSeen = false;
        stageFrac = 0;
        Serial.printf("[commission] stage %d of %d: %s\n", cur + 1, eventCount, events[cur].name);
    }

    void endRun(Phase p, const char *why)
    {
        closePrompt();
        releaseRing();
        runEndedAt = millis();
        snprintf(reason, sizeof(reason), "%s", why ? why : "");
        Serial.printf("[commission] run over: %s\n", p == Phase::Finished ? "all stages done" : reason);
        setPhase(p);
    }

    void start()
    {
        const FluidNCStatus &st = fluidNC.status();
        const char *busy = nullptr;
        if (!st.connected) busy = "Not connected.";
        else if (st.mode == MachineMode::Alarm) busy = "Clear the alarm first.";
        else if (st.jobActive || st.mode == MachineMode::Run || st.mode == MachineMode::Hold ||
                 st.mode == MachineMode::Homing)
            busy = "The machine is busy.";
        else if (uiBedMeshActive()) busy = "Bed mesh is running.";
        else if (uiParkActive()) busy = "Wait for Park to finish.";
        else if (uiSpiroPlotActive()) busy = "A spirograph is plotting.";
        if (!busy && !fluidNC.runFile(GCODE_PATH)) busy = "Couldn't start the job.";
        if (busy)
        {
            snprintf(notice, sizeof(notice), "%s", busy);
            noticeAt = millis();
            lastRefresh = 0;
            refresh();
            return;
        }
        notice[0] = '\0';
        cur = -1;
        curSeen = false;
        tagsSeen = false;
        tagRead = fluidNC.tpTagSeq();
        havePenTag = false;
        memset(homed, 0, sizeof(homed));
        stageFrac = 0;
        lastMode = st.mode;
        runStartedAt = millis();
        idleSince = 0;
        userPaused = false;
        stopSent = false;
        stopArmed = false;
        Serial.println("[commission] starting the commissioning plot");
        setPhase(Phase::Running);
    }

    void readTags()
    {
        uint32_t newest = fluidNC.tpTagSeq();
        char tag[FluidNCClient::TP_TAG_LEN];
        while (tagRead < newest)
        {
            tagRead++;
            if (!fluidNC.tpTag(tagRead, tag, sizeof(tag))) continue; // lapped: the plan covers it
            tagsSeen = true;
            if (!strncmp(tag, "TPSTAGE:", 8))
            {
                int i = atoi(tag + 8);
                advanceTo(i - 1);
            }
            else if (!strncmp(tag, "TPPEN:", 6))
            {
                // TPPEN:<n>:<NAME>:<#rrggbb>
                const char *name = strchr(tag + 6, ':');
                const char *col = name ? strchr(name + 1, ':') : nullptr;
                if (!name || !col) continue;
                size_t len = col - (name + 1);
                if (len >= sizeof(tagPen)) len = sizeof(tagPen) - 1;
                memcpy(tagPen, name + 1, len);
                tagPen[len] = '\0';
                if (!parseColour(col + 1, tagRgb)) tagRgb = 0x808080;
                havePenTag = true;
            }
        }
    }

    // SD:<pct> is the share of the file's bytes read, and the plan says
    // where each stage starts -- a stage the tags missed is still found.
    void placeFromPercent(const FluidNCStatus &st)
    {
        if (st.jobPercent < 0 || planBytes == 0) return;
        float pos = st.jobPercent / 100.0f * planBytes;
        int at = -1;
        for (int i = eventCount - 1; i >= 0; i--)
            if (pos >= events[i].startByte)
            {
                at = i;
                break;
            }
        if (at > cur) advanceTo(at);
        if (at == cur && cur >= 0 && events[cur].bytes)
        {
            float f = (pos - events[cur].startByte) / events[cur].bytes;
            stageFrac = f < 0 ? 0 : (f > 1 ? 1 : f);
        }
    }

    void onModeChange(MachineMode from, MachineMode to)
    {
        if (to == MachineMode::Homing)
        {
            int target = (cur >= 0 && events[cur].home && !curSeen) ? cur : nextOf(true, cur);
            if (target >= 0)
            {
                advanceTo(target);
                curSeen = true;
            }
        }
        if (from == MachineMode::Homing && to != MachineMode::Alarm && cur >= 0 && events[cur].home)
        {
            homed[cur] = true;
            Haptics::detent();
        }
        if (to == MachineMode::Hold)
        {
            // Ours (the Pause button, Job Progress): an ordinary pause.
            if (fluidNC.holdRequested())
            {
                userPaused = true;
                return;
            }
            int candidate = (cur >= 0 && !events[cur].home && !curSeen) ? cur : nextOf(false, cur);
            // With the tags reaching us, a pen change says so (TPSTAGE then
            // TPPEN just before the M0). Without, the Nth hold nobody here
            // asked for is the Nth pen change in the plan.
            if (havePenTag || (candidate >= 0 && (!tagsSeen || candidate == cur)))
            {
                if (candidate >= 0) advanceTo(candidate);
                curSeen = true;
                openPrompt(cur);
            }
            else userPaused = true; // held from elsewhere: terraForge, the web UI
        }
        if (from == MachineMode::Hold && to != MachineMode::Hold)
        {
            closePrompt();
            userPaused = false;
            havePenTag = false;
        }
    }

    void updateAttention()
    {
        if (prompt)
        {
            ScreenSleep::keepAwake(); // stays lit for as long as it's asking
            const AppSettings &cfg = Config::get();
            uint32_t strobeMs = (uint32_t)cfg.penStrobeMin * 60000UL;
            uint32_t remindMs = (uint32_t)cfg.penRemindMin * 60000UL;
            uint32_t waited = millis() - promptAt;
            uint32_t rgb = havePenTag ? tagRgb : events[promptEvent >= 0 ? promptEvent : 0].rgb;
            if (waited < strobeMs)
            {
                setRing(PanelRing::Attention::Strobe, rgb);
                return;
            }
            // Then a slow pulse, with a short strobe and a buzz every
            // reminder interval -- not strobing all afternoon.
            uint32_t since = waited - strobeMs;
            uint32_t burst = since / remindMs;
            bool inBurst = burst >= 1 && since % remindMs < BURST_MS;
            if (inBurst && burst != lastBurst)
            {
                lastBurst = burst;
                Haptics::alert();
                Serial.printf("[commission] still waiting for the %s pen (%lu min)\n",
                              havePenTag ? tagPen : penName(promptEvent), (unsigned long)(waited / 60000));
            }
            setRing(inBurst ? PanelRing::Attention::Strobe : PanelRing::Attention::Pulse, rgb);
            return;
        }
        // A home mid-run: the quieter treatment, a white sweep.
        if (fluidNC.status().mode == MachineMode::Homing) setRing(PanelRing::Attention::Sweep);
        else releaseRing();
    }

    void runUpdate()
    {
        const FluidNCStatus &st = fluidNC.status();
        if (!st.connected)
        {
            char why[96];
            snprintf(why, sizeof(why), "Lost the connection at %s.\nThe job may still be running.",
                     cur >= 0 ? events[cur].name : "the start");
            endRun(Phase::Ended, why);
            return;
        }

        readTags();
        placeFromPercent(st);

        MachineMode mode = st.mode;
        if (mode != lastMode)
        {
            onModeChange(lastMode, mode);
            lastMode = mode;
        }

        if (mode == MachineMode::Alarm)
        {
            char why[96];
            snprintf(why, sizeof(why), stopSent ? "Stopped at %s." : "The plotter alarmed\nat %s.",
                     cur >= 0 ? events[cur].name : "the start");
            endRun(Phase::Ended, why);
            return;
        }

        if (idleMode(mode))
        {
            if (!idleSince) idleSince = millis();
            else if (millis() - idleSince > END_IDLE_MS)
            {
                char why[96];
                if (cur == eventCount - 1 && curSeen) endRun(Phase::Finished, nullptr);
                else if (cur < 0) endRun(Phase::Ended, "The plotter didn't\nstart the job.");
                else
                {
                    snprintf(why, sizeof(why), "The job ended at %s,\nbefore the last stage.", events[cur].name);
                    endRun(Phase::Ended, why);
                }
                return;
            }
        }
        else idleSince = 0;

        if (confirmArmed && millis() - armedAt > CONFIRM_MS) confirmArmed = false;
        if (stopArmed && millis() - stopArmedAt > STOP_ARM_MS) stopArmed = false;
        updateAttention();
    }

    // ---- actions ----
    void resumeClick()
    {
        if (!confirmArmed)
        {
            confirmArmed = true;
            armedAt = millis();
        }
        else
        {
            confirmArmed = false;
            fluidNC.resume();
            Serial.println("[commission] resume sent");
        }
        lastRefresh = 0;
        refresh();
    }

    void togglePause()
    {
        MachineMode m = fluidNC.status().mode;
        if (m == MachineMode::Hold && !prompt) fluidNC.resume();
        // Never during a home: a feed hold there aborts the cycle, and
        // FluidNC alarms.
        else if (m == MachineMode::Run) fluidNC.feedHold();
    }

    void stopClick()
    {
        if (!stopArmed)
        {
            stopArmed = true;
            stopArmedAt = millis();
        }
        else
        {
            stopArmed = false;
            stopSent = true;
            // The same feed hold + soft reset as E-Stop and Job Progress.
            fluidNC.feedHold();
            fluidNC.softReset();
        }
        lastRefresh = 0;
        refresh();
    }

    void primary()
    {
        switch (phase)
        {
            case Phase::Missing: startCheck(); break;
            case Phase::Ready: start(); break;
            case Phase::Running:
                if (prompt) resumeClick();
                else togglePause();
                break;
            case Phase::Finished:
            case Phase::Ended:
                startCheck();
                UiNav::goHome();
                break;
            default: break;
        }
    }

    void primaryCb(lv_event_t *e) { (void)e; primary(); }
    void resumeCb(lv_event_t *e) { (void)e; if (prompt) resumeClick(); }
    void pauseCb(lv_event_t *e) { (void)e; togglePause(); }
    void stopCb(lv_event_t *e) { (void)e; stopClick(); }

    // ---- drawing ----
    // One arc per stage round the edge, clockwise from the lower left:
    // done stages solid in their pen's colour, the current one filling with
    // its progress, the rest faint. The bottom is left open for the back
    // button and the stop pip, which the ring would otherwise run under.
    const float ARC_START = 122.0f; // degrees, LVGL's: 0 at 3 o'clock, clockwise
    const float ARC_SWEEP = 296.0f;
    const float ARC_GAP = 4.0f;
    // What each arc was last given, so a refresh only touches the ones that
    // changed: an arc's box is most of the screen, and every restyle
    // redraws it.
    struct ArcShown
    {
        int16_t end;
        lv_opa_t ind;
        bool lit;
    };
    ArcShown arcShown[MAX_EVENTS];

    void layoutArcs()
    {
        for (int i = 0; i < MAX_EVENTS; i++) arcShown[i] = {-1, 0, false};
        int n = eventCount > 0 ? eventCount : 1;
        float seg = ARC_SWEEP / n;
        for (int i = 0; i < MAX_EVENTS; i++)
        {
            bool used = i < eventCount;
            show(arcs[i], used);
            show(arcLbls[i], used);
            if (!used) continue;
            lv_obj_t *a = arcs[i];
            lv_arc_set_rotation(a, (uint16_t)((int)lroundf(ARC_START + i * seg + ARC_GAP / 2) % 360));
            lv_arc_set_bg_angles(a, 0, (uint16_t)(seg - ARC_GAP));
            lv_arc_set_angles(a, 0, 0);
            lv_color_t c = penColour(events[i].rgb);
            lv_obj_set_style_arc_color(a, c, LV_PART_MAIN);
            lv_obj_set_style_arc_color(a, c, LV_PART_INDICATOR);

            float mid = (ARC_START + i * seg + seg / 2) * (float)M_PI / 180.0f;
            float r = pxf(91);
            lv_obj_align(arcLbls[i], LV_ALIGN_CENTER, (lv_coord_t)lroundf(r * cosf(mid)),
                         (lv_coord_t)lroundf(r * sinf(mid)));
        }
    }

    void refreshArcs()
    {
        bool finished = phase == Phase::Finished;
        bool running = phase == Phase::Running || phase == Phase::Ended;
        float seg = ARC_SWEEP / (eventCount > 0 ? eventCount : 1) - ARC_GAP;
        for (int i = 0; i < eventCount; i++)
        {
            bool done = finished || (running && i < cur);
            bool current = running && i == cur && !finished;
            float fill = done ? 1.0f : (current ? stageFrac : 0.0f);
            lv_opa_t mainOpa = LV_OPA_30;
            lv_opa_t indOpa = LV_OPA_COVER;
            if (current && prompt && i == promptEvent)
            {
                // The change segment pulses while it waits.
                fill = 1.0f;
                float s = 0.5f + 0.5f * sinf(millis() * 2.0f * (float)M_PI / 1200.0f);
                indOpa = (lv_opa_t)(60 + 195 * s);
            }
            ArcShown &was = arcShown[i];
            int16_t end = (int16_t)(seg * fill);
            if (was.end < 0) lv_obj_set_style_arc_opa(arcs[i], mainOpa, LV_PART_MAIN); // first time only
            if (end != was.end) lv_arc_set_angles(arcs[i], 0, (uint16_t)end);
            if (indOpa != was.ind) lv_obj_set_style_arc_opa(arcs[i], indOpa, LV_PART_INDICATOR);

            char buf[16];
            snprintf(buf, sizeof(buf), "%s%s", events[i].name, homed[i] && running ? " " LV_SYMBOL_OK : "");
            setText(arcLbls[i], buf);
            bool lit = done || current;
            if (was.end < 0 || lit != was.lit)
                lv_obj_set_style_text_color(arcLbls[i], lit ? Palette::text() : Palette::textFaint(), 0);
            was = {end, indOpa, lit};
        }
    }

    void setSwatch(lv_obj_t *sw, int event, bool fromTag)
    {
        uint32_t rgb = fromTag ? tagRgb : (event >= 0 && event < eventCount ? events[event].rgb : 0x808080);
        lv_obj_set_style_bg_color(sw, penColour(rgb), 0);
    }

    void setPrimary(const char *text)
    {
        show(primaryBtn, text != nullptr);
        if (text) setText(primaryLbl, text);
    }

    void refreshMain()
    {
        char buf[96];
        lv_obj_set_style_text_color(subLbl, Palette::textMuted(), 0);
        lv_obj_set_style_text_color(bodyLbl, Palette::text(), 0);
        show(runBtns, phase == Phase::Running);
        show(bigRow, phase == Phase::Ready || phase == Phase::Running || phase == Phase::Finished);
        show(swatch, phase == Phase::Ready || phase == Phase::Running);

        switch (phase)
        {
            case Phase::Checking:
                setText(titleLbl, "Commissioning");
                setText(bodyLbl, "Looking for the plot\non the SD card...");
                setText(subLbl, "");
                setPrimary(nullptr);
                break;

            case Phase::Missing:
                setText(titleLbl, "Commissioning");
                setText(bodyLbl, reason);
                lv_obj_set_style_text_color(bodyLbl, Palette::accent(), 0);
                setText(subLbl, "Upload it with terraForge\nor the FluidNC web UI.");
                setPrimary(LUCIDE_REFRESH_CW " Check again");
                break;

            case Phase::Ready:
                setText(titleLbl, "Commissioning");
                setText(bigLbl, penName(0));
                setSwatch(swatch, 0, false);
                snprintf(buf, sizeof(buf), "Load the %s pen", penName(0));
                setText(bodyLbl, buf);
                if (notice[0] && millis() - noticeAt < NOTICE_MS)
                {
                    setText(subLbl, notice);
                    lv_obj_set_style_text_color(subLbl, Palette::accent(), 0);
                }
                else if (cardBytes && planBytes && cardBytes != planBytes)
                {
                    setText(subLbl, "Plan and G-code differ:\nregenerate both.");
                    lv_obj_set_style_text_color(subLbl, Palette::accent(), 0);
                }
                else
                {
                    snprintf(buf, sizeof(buf), "%d homes, %d pen changes.\nClear the bed, then start.", homeCount(),
                             eventCount - homeCount());
                    setText(subLbl, buf);
                }
                setPrimary(LUCIDE_PLAY " Start");
                break;

            case Phase::Running:
            {
                const FluidNCStatus &st = fluidNC.status();
                if (cur < 0)
                {
                    setText(titleLbl, "Starting...");
                    setText(bigLbl, penName(0));
                    setSwatch(swatch, 0, false);
                }
                else
                {
                    snprintf(buf, sizeof(buf), "Stage %d of %d", cur + 1, eventCount);
                    setText(titleLbl, buf);
                    setText(bigLbl, events[cur].name);
                    setSwatch(swatch, cur, false);
                }
                if (stopArmed)
                {
                    setText(bodyLbl, "Tap stop again to end");
                    lv_obj_set_style_text_color(bodyLbl, Palette::accent(), 0);
                }
                else if (st.mode == MachineMode::Homing) setText(bodyLbl, "Homing...");
                else if (st.mode == MachineMode::Hold) setText(bodyLbl, "Paused");
                else if (cur < 0) setText(bodyLbl, "Waiting for the job");
                else
                {
                    snprintf(buf, sizeof(buf), "Drawing in %s", penName(cur));
                    setText(bodyLbl, buf);
                }

                int next = cur + 1;
                if (next >= eventCount) snprintf(buf, sizeof(buf), "Last stage");
                else if (events[next].home) snprintf(buf, sizeof(buf), "Next: home (%s)", events[next].name);
                else snprintf(buf, sizeof(buf), "Next: pen change " LV_SYMBOL_RIGHT " %s", events[next].pen);
                setText(subLbl, buf);
                setPrimary(nullptr);
                setText(pauseLbl, st.mode == MachineMode::Hold ? LUCIDE_PLAY : LUCIDE_PAUSE);
                lv_obj_set_style_bg_color(stopBtn, stopArmed ? Palette::accent() : Palette::alert(), 0);
                break;
            }

            case Phase::Finished:
            {
                setText(titleLbl, "Commissioning");
                setText(bigLbl, "Done");
                char t[16];
                formatTime(t, sizeof(t), runEndedAt - runStartedAt);
                snprintf(buf, sizeof(buf), "All %d stages in %s", eventCount, t);
                setText(bodyLbl, buf);
                setText(subLbl, "Read stations A-D and fill\nin the log table.");
                setPrimary(LUCIDE_CHECK " Done");
                break;
            }

            case Phase::Ended:
                setText(titleLbl, "Commissioning");
                setText(bodyLbl, reason);
                lv_obj_set_style_text_color(bodyLbl, Palette::accent(), 0);
                setText(subLbl, "");
                setPrimary(LUCIDE_CHECK " Done");
                break;
        }
    }

    void refreshPrompt()
    {
        char buf[96];
        int ev = promptEvent;
        const char *pen = havePenTag ? tagPen : penName(ev);
        snprintf(buf, sizeof(buf), "%s " LV_SYMBOL_BULLET " pen change", ev >= 0 ? events[ev].name : "");
        setText(penHeadLbl, buf);
        setSwatch(penSwatch, ev, havePenTag);
        snprintf(buf, sizeof(buf), "Load the %s pen", pen);
        setText(penLoadLbl, buf);
        snprintf(buf, sizeof(buf), "Remove %s, fit %s", ev > 0 ? penName(ev - 1) : "the old pen", pen);
        setText(penStepsLbl, buf);
        char t[16];
        formatTime(t, sizeof(t), millis() - promptAt);
        snprintf(buf, sizeof(buf), "Waiting %s", t);
        setText(penWaitLbl, buf);
        setText(resumeLbl, confirmArmed ? "Click again" : LUCIDE_PLAY " Resume");
        if (confirmArmed) setText(penWaitLbl, "Click again to resume");
        lv_obj_set_style_bg_color(resumeBtn, confirmArmed ? Palette::accent() : Palette::bgSecondary(), 0);
        lv_obj_set_style_text_color(resumeLbl, confirmArmed ? Palette::accentFg() : Palette::text(), 0);
    }

    lv_obj_t *screenObj = nullptr;

    void refresh()
    {
        // Only while it's on screen: OnShow catches it up.
        if (!mainCol || lv_scr_act() != screenObj) return;
        show(overlay, prompt);
        show(mainCol, !prompt);
        if (prompt) refreshPrompt();
        else refreshMain();
        refreshArcs();
    }

    lv_obj_t *makeLabel(lv_obj_t *parent, const lv_font_t *font, lv_color_t colour)
    {
        lv_obj_t *l = lv_label_create(parent);
        lv_label_set_text(l, "");
        lv_obj_set_style_text_font(l, font, 0);
        lv_obj_set_style_text_color(l, colour, 0);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        return l;
    }

    lv_obj_t *makeColumn(lv_obj_t *parent, lv_coord_t h, lv_coord_t y)
    {
        lv_obj_t *col = lv_obj_create(parent);
        lv_obj_remove_style_all(col);
        lv_obj_set_size(col, px(176), h);
        lv_obj_align(col, LV_ALIGN_CENTER, 0, y);
        lv_obj_set_flex_flow(col, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_row(col, px(4), 0);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_clear_flag(col, LV_OBJ_FLAG_CLICKABLE);
        return col;
    }

    lv_obj_t *makeSwatch(lv_obj_t *parent, lv_coord_t size)
    {
        lv_obj_t *sw = lv_obj_create(parent);
        lv_obj_remove_style_all(sw);
        lv_obj_set_size(sw, size, size);
        lv_obj_set_style_radius(sw, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_opa(sw, LV_OPA_COVER, 0);
        // An outline, so a black pen on a dark theme is still a dot.
        lv_obj_set_style_border_color(sw, Palette::textMuted(), 0);
        lv_obj_set_style_border_width(sw, px(2), 0);
        lv_obj_clear_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        return sw;
    }

    lv_obj_t *makePill(lv_obj_t *parent, lv_coord_t w, lv_event_cb_t cb, lv_obj_t **outLbl)
    {
        lv_obj_t *btn = lv_btn_create(parent);
        lv_obj_set_size(btn, w, px(30));
        lv_obj_set_style_bg_color(btn, Palette::accent(), 0);
        lv_obj_set_style_bg_color(btn, Palette::accentHover(), LV_STATE_PRESSED);
        lv_obj_set_style_radius(btn, px(15), 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_obj_set_style_text_font(lbl, &UI_ICONS_14, 0); // icon + word
        lv_obj_set_style_text_color(lbl, Palette::accentFg(), 0);
        lv_obj_center(lbl);
        *outLbl = lbl;
        return btn;
    }

    lv_obj_t *makeRoundBtn(lv_obj_t *parent, lv_color_t bg, const char *icon, lv_color_t fg, lv_event_cb_t cb,
                           lv_obj_t **outLbl)
    {
        lv_obj_t *btn = lv_btn_create(parent);
        lv_obj_set_size(btn, px(40), px(40));
        lv_obj_set_style_radius(btn, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(btn, bg, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        lv_obj_add_event_cb(btn, cb, LV_EVENT_CLICKED, NULL);
        lv_obj_t *lbl = lv_label_create(btn);
        lv_label_set_text(lbl, icon);
        lv_obj_set_style_text_font(lbl, &UI_ICONS_18, 0);
        lv_obj_set_style_text_color(lbl, fg, 0);
        lv_obj_center(lbl);
        if (outLbl) *outLbl = lbl;
        return btn;
    }
}

lv_obj_t *uiCommissionCreate()
{
    lv_obj_t *scr = lv_obj_create(NULL);
    screenObj = scr;
    lv_obj_set_style_bg_color(scr, Palette::bgApp(), 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    // ---- the ordinary view: what's happening, and the buttons ----
    mainCol = makeColumn(scr, px(118), px(-20));
    titleLbl = makeLabel(mainCol, &UI_FONT_12, Palette::textMuted());
    bigRow = lv_obj_create(mainCol);
    lv_obj_remove_style_all(bigRow);
    lv_obj_set_size(bigRow, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(bigRow, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(bigRow, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(bigRow, px(8), 0);
    lv_obj_clear_flag(bigRow, LV_OBJ_FLAG_CLICKABLE);
    swatch = makeSwatch(bigRow, px(18));
    bigLbl = makeLabel(bigRow, &UI_FONT_32, Palette::text());
    bodyLbl = makeLabel(mainCol, &UI_FONT_14, Palette::text());
    lv_label_set_long_mode(bodyLbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(bodyLbl, px(170));
    subLbl = makeLabel(mainCol, &UI_FONT_12, Palette::textMuted());
    lv_label_set_long_mode(subLbl, LV_LABEL_LONG_WRAP);
    lv_obj_set_width(subLbl, px(170));

    // 120 wide: the lowest stage labels sit either side of it.
    primaryBtn = makePill(scr, px(120), primaryCb, &primaryLbl);
    lv_obj_align(primaryBtn, LV_ALIGN_CENTER, 0, px(56));

    runBtns = lv_obj_create(scr);
    lv_obj_remove_style_all(runBtns);
    lv_obj_set_size(runBtns, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(runBtns, LV_FLEX_FLOW_ROW);
    lv_obj_set_style_pad_column(runBtns, px(16), 0);
    lv_obj_clear_flag(runBtns, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(runBtns, LV_ALIGN_CENTER, 0, px(52));
    makeRoundBtn(runBtns, Palette::bgSecondary(), LUCIDE_PAUSE, Palette::text(), pauseCb, &pauseLbl);
    stopBtn = makeRoundBtn(runBtns, Palette::alert(), LUCIDE_SQUARE, Palette::alertFg(), stopCb, nullptr);

    // ---- the pen-change prompt: over everything but the stage ring ----
    overlay = lv_obj_create(scr);
    lv_obj_remove_style_all(overlay);
    lv_obj_set_size(overlay, lv_pct(100), lv_pct(100));
    lv_obj_set_style_bg_color(overlay, Palette::bgApp(), 0);
    lv_obj_set_style_bg_opa(overlay, LV_OPA_COVER, 0);
    lv_obj_clear_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    // Below the two top stage labels, above the Resume pill.
    lv_obj_t *penCol = makeColumn(overlay, px(120), px(-14));
    penHeadLbl = makeLabel(penCol, &UI_FONT_12, Palette::textMuted());
    penSwatch = makeSwatch(penCol, px(36));
    penLoadLbl = makeLabel(penCol, &UI_FONT_18, Palette::text());
    penStepsLbl = makeLabel(penCol, &UI_FONT_12, Palette::textMuted());
    penWaitLbl = makeLabel(penCol, &UI_FONT_12, Palette::textFaint());
    resumeBtn = makePill(overlay, px(120), resumeCb, &resumeLbl);
    lv_obj_align(resumeBtn, LV_ALIGN_CENTER, 0, px(60));
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_HIDDEN);

    // ---- the stage ring, over both ----
    for (int i = 0; i < MAX_EVENTS; i++)
    {
        lv_obj_t *a = lv_arc_create(scr);
        lv_obj_set_size(a, px(226), px(226));
        lv_obj_center(a);
        lv_obj_remove_style(a, NULL, LV_PART_KNOB);
        lv_obj_clear_flag(a, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_arc_width(a, px(9), LV_PART_MAIN);
        lv_obj_set_style_arc_width(a, px(9), LV_PART_INDICATOR);
        lv_obj_set_style_arc_rounded(a, false, LV_PART_MAIN);
        lv_obj_set_style_arc_rounded(a, false, LV_PART_INDICATOR);
        lv_arc_set_range(a, 0, 100);
        lv_obj_add_flag(a, LV_OBJ_FLAG_HIDDEN);
        arcs[i] = a;
        arcLbls[i] = makeLabel(scr, &UI_FONT_12, Palette::textFaint());
        lv_obj_add_flag(arcLbls[i], LV_OBJ_FLAG_HIDDEN);
    }

    addBackButton(scr);
    // The run homes the machine and moves it about the bed.
    addEstopButton(scr);

    refresh();
    return scr;
}

void uiCommissionOnShow()
{
    // The card may have changed since the last look; a summary stays up
    // until it's dismissed.
    if (phase == Phase::Missing || phase == Phase::Ready) startCheck();
    else refresh();
}

bool uiCommissionActive() { return phase == Phase::Running; }

void uiCommissionHandleRotate(int32_t delta) { (void)delta; }

void uiCommissionHandleClick() { primary(); }

void uiCommissionUpdate()
{
    if (!mainCol) return;
    if (phase == Phase::Checking) serviceCheck();
    else if (phase == Phase::Running) runUpdate();

    // The prompt's clock and the pulsing segment move on their own.
    if (millis() - lastRefresh >= REFRESH_MS)
    {
        lastRefresh = millis();
        refresh();
    }
}

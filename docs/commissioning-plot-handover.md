# Handover: commissioning plot on terraDial (pen-change prompts, homing stages)

You're picking this up from a chat session. Ed (terraPen, terrapen.xyz) has a new **A2X commissioning plot**: a G-code job that homes the machine several times, swaps pens twice, and logs each event on the paper so he can read homing repeatability and pen-to-pen registration. He wants **terraDial to run it and guide the operator**: show the job's stages, and when the plotter pauses for a pen change, **wake the screen, strobe the LED ring and prompt for the next pen** until someone acts.

Build it as a new screen beside the bed-mesh wizard (`src/display/ui_bedmesh.*`, commit 3fb3ff2). Copy that commit's patterns: how it's wired into nav, settings, the knob, the main-loop update and the "busy" guards.

## The plot (already made)
- Generator: `tools/commissioning/make_commissioning_plot.py` (Python 3, needs `pip install Hershey-Fonts`). Running `python make_commissioning_plot.py out` writes:
  - `commissioning_full.gcode`: the whole job, about 0.5 MB.
  - Six `stage_N_<event>_<pen>.gcode` files: the same job split into stages.
  - `commissioning_plot.svg` and a preview.
- Settings are at the top of the script: `PENS`, `EVENTS`, `DRAW_F`, `PARK`, and `PEN_UP`/`PEN_DOWN` (`G0Z5`/`G0Z0`, terraForge's defaults). The bed is A2 landscape, 594×420, origin bottom-left.
- Event sequence (`EVENTS`):

  | # | Event | Kind | Pen |
  |---|---|---|---|
  | 1 | H1 | `$H` home | black |
  | 2 | H2 | `$H` home | black |
  | 3 | C2 | pen change | red |
  | 4 | H3 | `$H` home | red |
  | 5 | C3 | pen change | blue |
  | 6 | H4 | `$H` home | blue |

- **A home** is `G0Z5`, `$H`, `G90`, then that event's marks are drawn.
- **A pen change** is:
  1. `G0Z5`
  2. A move to `PARK` (297,20).
  3. `(MSG, Load RED pen then resume)`
  4. `M0`
- After every event, the pen draws a vernier row in each corner station (A–D), a ring on each station's bullseye, one diameter through the centre rosette, and a line in the log table. Then comes that pen's share of the geometry.

## Generator changes to make first
1. **Machine-readable pen-change messages.** Change the MSG to `(MSG,TPPEN:<n>:<NAME>:<#rrggbb>)`, for example `(MSG,TPPEN:2:RED:#d22b2b)`. Then the dial can parse the pen name and colour without a sidecar.
2. **Stage markers.** Before each event, add `(MSG,TPSTAGE:<i>:<N>:<event>)`, for example `(MSG,TPSTAGE:3:6:C2)`. Put it before the `$H` or `M0`.
3. **Sidecar plan.** Write `commissioning_plan.json` next to the G-code: version, the events (name, kind, pen name and colour), the number of G-code lines per stage, and the total. The dial falls back on it if MSG lines don't reach it (see below).
4. Add the generated `.gcode` files to `.gitignore` if you'd rather not commit 0.5 MB. Keep the script and the plan JSON.

## Verify before relying on it (FluidNC version on the A2X)
- **`M0` behaviour.** `M0` should leave the job in **Hold** (status `Hold:0`) until `~` cycle start. Confirm this when the job runs from SD (`$SD/Run`). Use `src/net/machine_sim.*` to emulate it for demo mode, and check the real firmware. If `M0` does something else (for example ends the job or is ignored), stop and tell Ed. The fallback is to swap `M0` for a dwell plus a feed hold the dial sends itself, which is a much worse design.
- **`(MSG,...)` comments.** Check whether `(MSG,...)` comments in an SD job reach **the dial's WebSocket channel** as `[MSG:...]` lines. FluidNC may only echo them to the channel that started the job, or not at all.
  - If they don't arrive, drive everything from the plan JSON. The Nth unexplained Hold during this job is the Nth `C` event. Count `Homing` mode entries for the `H` events.
  - Status reports carry the SD percentage. Combined with the plan's per-stage line counts, that's a fallback way to place stage progress.
- `fluidnc_client.cpp` currently drops `[MSG:DBG:` lines and stores other MSGs in `lastMessage` (56 chars), so make sure `TPPEN`/`TPSTAGE` lines aren't truncated or lost. Add a small dedicated hook, for example `FluidNCStatus::tpTag` plus a sequence counter bumped on each one, rather than overloading `lastMessage`.

## What to build

### 1. Entry point (Settings > Machine)
- Add a **COMMISSIONING** section under BED MESH in `ui_settings.cpp` (`addBedMeshControls` is the pattern), with a **Run commissioning plot** row. Add `UiNav::goCommission()`, mirroring `goBedMesh()`.
- On open, check that `commissioning/commissioning_full.gcode` (and the plan JSON) exist on the SD card, using the existing SD listing. Listing is already held while the machine is busy (`listingUnsafe()`), so respect that.
  - **If the files are missing,** say so and tell the operator to upload them with terraForge or the FluidNC web UI. Don't try `requestSdUpload()`: it's for small files and holds the whole body in a `String`.
  - **If they're present,** show an intro screen with the stage strip, then "Load the **BLACK** pen", then a Start button that calls `fluidNC.runFile("commissioning/commissioning_full.gcode")`.
- Refuse to start while `uiBedMeshActive()`, a park is running, a spiro plot is running or a job is active, the same as the bed-mesh guards. Export `uiCommissionActive()` so those features refuse to start over this one.

### 2. Stage view (while the job runs)
- **Stage ring.** An outer ring of 6 arc segments, one per event, with the gaps lined up on the dial. Each segment is drawn in its pen colour, and the label sits on the arc (H1, H2, C2…). Done stages are solid, the current one fills with stage progress and upcoming ones are outlined. `radial_ring.*` probably has the arc helpers.
- **Centre.** The current event name, large, plus the loaded pen as a filled swatch dot, and "Homing…" while mode is Homing. Show the next event underneath, for example "Next: pen change → RED".
- A miniature of the plot's rosette is optional but nice: one diameter per finished event, at 30° steps in its pen colour, like the paper.
- **Interplay with Job Progress.** `ui_nav.cpp` auto-navigates to Job Progress when a job starts. While a commissioning run is active, send it to the commission screen instead, or show the stage ring as a layer on Job Progress. Pick whichever is less invasive. Pause and Stop must stay reachable (same feedHold + softReset as E-Stop).
- Like bed mesh and park, the sequence logic runs from the main loop (`uiCommissionUpdate()`), so looking away from the screen doesn't abandon it.

### 3. Pen-change prompt (the main ask)
**Trigger.** The commissioning run is active, mode goes to **Hold**, and either a `TPPEN` tag has arrived or (in plan-fallback mode) the next planned event is a `C`. A Hold the operator caused from the dial must **not** count: track whether the dial sent `!` itself.

**Screen.**
- A full-screen takeover: a big swatch of the next pen colour and "Load the RED pen".
- A step line: "1 Remove BLACK · 2 Fit RED · 3 Click to resume".
- The stage ring stays visible around the edge, with the change segment pulsing.
- Show the time waiting, counting up.

**Knob.** A click asks "Resume?" with a second click to confirm, then sends `fluidNC.resume()` (`~`). Turning the knob does nothing. In particular it must never jog: the head is parked, and a nudge would wreck the registration being measured.

**Wake the screen.** `ScreenSleep` has no programmatic wake today; waking only comes from input, which is then swallowed. Add `ScreenSleep::wakeForAttention()`. It should:
- Turn the backlight on and reset the idle timer.
- Hold sleep off while the prompt is up (like `keepAwake()`).
- Call `setLowPower(false)` in `main.cpp`, so the frame repaints and Wi-Fi leaves power-save.

Keep the swallow rule: the **first** input after an attention wake still shouldn't act. A wake with no user input means the first touch may be someone reaching for it blind. Doing nothing on that touch, then letting the confirm-click design handle the rest, is fine.

**Strobe the ring.**
- Add an attention effect to `PanelRing`: either `setAttention(bool on, uint32_t rgb)` or a new pseudo-mode that overrides `MachineMode::Hold`'s amber `beat()`.
- Flash in the **next pen's colour**, alternating with white, so the light itself says which pen.
- **Stay at or below 3 flashes per second** (photosensitivity guidance). A 2 Hz on/off with a soft edge is plenty to catch the eye across the studio.
- It overrides the manual brightness, like the Hold/Alarm pulses. Turn it off on resume, stop, alarm or disconnect.
- Fire `Haptics` once when the prompt opens too.

**Reminder interval.** If nobody responds:
- After **2 minutes**, drop the ring to a slower pulse so it isn't strobing all afternoon.
- **Every 5 minutes** after that, do a short burst of the full strobe plus a haptic tick.
- Put both intervals in `Config` (`settings.h`/`.cpp`) with these defaults, and expose them in Settings > Machine > Commissioning. Ed asked for "intervals" here.

**Homing stages.** These need no prompt, but give them the same "attention" treatment at a lower intensity: a white ring sweep during `Homing`, then a tick on the stage ring when the home completes.

### 4. End of run
When the job ends (the `ended` logic in `ui_nav.cpp`), show a summary:
- All 6 stages ticked, and the total time.
- "Read stations A–D and fill in the log table".
- The usual Done ring.

A later step (not now) is entering the vernier readings on the knob and saving them to SD as JSON for terraForge. Leave a TODO, but don't build it.

### 5. Demo mode
Teach `machine_sim` to treat `M0` as Hold until `~`, and to emit `[MSG:TPPEN...]`/`[MSG:TPSTAGE...]`. Make it possible to drive the whole flow with no plotter (a short fake job is fine). Add the screen to `demo_tour` if it fits.

## Constraints and house style
- PlatformIO, Arduino, `espressif32@7.1.3` pinned, LVGL 8, LovyanGFX. Use the existing `Palette::` colours, `UI_FONT_*`, `px()` and Lucide icons, and support all three themes: Dark, Light and terraPen.
- All network calls go through `FluidNCClient`'s queue. Never touch the WebSocket from the UI task.
- Never send a rapid that could lower the pen. The G-code already lifts before every move, so the dial shouldn't add moves of its own during the run.
- Commit messages follow the repo's style: a plain-English summary line, then a body explaining the why. End each with the `Co-Authored-By` line the repo already uses.
- Add `docs/screens/commission-*.svg` mockups via `tools/gen_screens.py` if that's how the other screens are documented.

## Done means
- It builds clean.
- The full flow runs end to end in demo mode.
- On the real A2X:
  - It survives the two `M0` pauses and four homes.
  - The screen wakes from sleep at each pen change, and the ring strobes in the right colour.
  - Resume continues the job and the strobe stops.
- `KNOWN_ISSUES.md` records anything about the FluidNC `M0`/MSG behaviour.

> **Update, 14 Nov 2026:** this has now been built. The bridge is in `Documents\GitHub\terraLink` (see its README). It passes its simulated tests and compiles, but has not yet run on a real plotter. The notes below are the original brief.

# Handover: make terraDial drive AxiDraw / NextDraw plotters

You're picking this up from an earlier session. Ed (terraPen, terrapen.xyz) makes and sells **terraDial**, a round touch and knob pendant (ESP32-S3) for pen plotters. Today it only speaks **FluidNC**. He wants it to work with **AxiDraw and NextDraw** (and the EBB-based iDraw clones), **as a product to sell** to those owners. Research and design are finished; no code has been written yet. Your job is to build it.

## Decisions already made (by Ed)
- **Approach: an ESP32-S3 bridge.** A small ESP32-S3 board plugs into the plotter's USB port as a **USB host**. It joins Wi-Fi and **pretends to be FluidNC 3.x** to terraDial. It turns what the dial sends into EBB serial commands. terraDial's firmware should need little or no change.
- **It is for sale**, not a one-off. It needs pen-servo profiles, model presets, a setup web page and docs.
- Rejected: a Raspberry Pi bridge (costlier, slow boot), and having the dial act as the USB host directly (the Knob's USB-C is muxed between two chips, it would have to supply 5 V from its battery, and it would tether the dial).
- Working name: **terraLink**. It is a placeholder, so ask Ed before using it publicly. Put it in a new folder `Documents\GitHub\terraLink` (its own PlatformIO project, later its own repo), not inside terraDial.

## Where things are
- terraDial repo: `Documents\GitHub\terraDial` (github theworkisthework/terraDial). PlatformIO, Arduino framework, `espressif32@7.1.3` pinned, ESP32-S3R8. Libraries: WebSockets (links2004), ArduinoJson 7, LVGL 8, LovyanGFX.
- Read these first:
  - `src/net/fluidnc_client.{h,cpp}`: the exact protocol the dial speaks.
  - `src/net/machine_sim.{h,cpp}`: a **software FluidNC emulator already used for demo mode**. Its status-report format, ok/error pacing, inbox and planner-full behaviour, and `listJson()` are the template for the bridge's protocol layer. Reuse that structure; it is Ed's own code.

## What the bridge must emulate (from fluidnc_client.cpp)
- **Discovery:** the dial resolves an mDNS host (user setting), then calls `GET http://host:80/command?plain=%5BESP800%5D`. Reply with something like `FW version: FluidNC v3.7.8 (terraLink) # FW target:grbl-embedded # webcommunication: Sync: 81 # hostname:terralink # axis:3`. The dial reads the major version and the `Sync:` port.
- **WebSocket on port 81** (the 3.x layout), so a plain `WebServer` on 80 plus `WebSocketsServer` on 81 works. The dial connects to `/?independent_session=1`.
- **On connect** the dial sends `$Report/Interval=100` and `?`. Auto-reports are per client.
- **Status line:** `<Idle|MPos:x,y,z|FS:feed,0|WCO:x,y,z|SD:pct,filename>`. States are Idle, Run, Jog, Hold:0, Home, Alarm. Send `SD:` only while a stored job runs.
- **Every line gets exactly one `ok` or `error:N`**, in order. The dial counts them to track acks. Hold the reply while the planner is full; that is the flow control. Use `error:9` for motion while alarmed and `error:8` for not idle.
- **Realtime bytes:** `?`, `!` (feed hold), `~` (resume), `0x18` (soft reset), `0x85` (jog cancel, which the dial sends before every jog).
- **Lines:**
  - `$X`, `$H`
  - `$J=G91 G21 X.. F..`
  - `G10 L20 P0 X0` (per-axis set zero)
  - `$SD/Run=path`, `$SD/Delete=path`
  - `G90 G53 G0 Y<max> F..` (park)
  - Streamed `G0`/`G1` from the spirograph
  - Pen commands: **`G0Z5` = pen up, `G0Z0` = pen down** (user-editable, defaults in `include/jog_config.h`). Z jogs are capped at 1 mm.
- **Files:** `GET /upload?path=/dir` returns `{"files":[{"name":"..","size":"123"}],"path":"/dir","status":"Ok"}`, with folder size `-1` (match machine_sim's listJson). Also implement `POST /upload` (multipart) and delete, so terraForge (github theworkisthework/terraForge, `src/machine/fluidnc.ts`) can upload jobs. Check terraForge's exact upload calls there.

## EBB facts (verified against evil-mad.github.io/EggBot/ebb.html)
- USB CDC serial. Commands end with CR. Legacy replies end `OK\r\n`; errors start with `!`. Some queries (V, QG, QM) send no OK, and QS sends `a,b\n\rOK\r\n`. Use **legacy mode** so firmware 2.x works too. NextDraw needs firmware **3.0.2+**.
- **XM,duration_ms,A,B** is the mixed-axis move: motor1 = A+B, motor2 = A−B. So A = X steps, B = Y steps.
  - Limit: 25,000 steps/s on each motor after the sum and difference. Duration must be ≥ 1 ms. A=B=0 is a delay.
  - Resolution: **80 steps/mm** (2032 per inch at 1/16 microstepping, `EM,1,1`). Make it configurable.
- `EM,0,0` disables motors. `EM,1,1` enables at 1/16. Enabling **resets the step counters**. `CS` clears them.
- `HM,freq[,p1,p2]` homes: it waits for the FIFO, then moves in a straight line to step 0,0. AxiDraws have **no limit switches**. Home is wherever the carriage sat when the motors were enabled, which is the AxiDraw convention.
- `QS` returns the motor step positions: X = (m1+m2)/2 and Y = (m1−m2)/2 in steps.
  - `QG` returns a hex status byte. Bit 6 = power lost (motor supply missing), bit 4 = pen up, bits 2/1 = motors moving, bit 0 = FIFO not empty.
  - `ES` is an immediate stop that flushes the FIFO.
  - `CU,4,n` sets the FIFO depth (firmware 3.x; the maximum comes from `QU,2`). The default FIFO is tiny, and the parser blocks when it is full, which gives natural flow control.
- **Pen:**
  - `SP,1[,ms[,pin]]` moves to Servo_Min (SC,4) = **pen up**. `SP,0` moves to Servo_Max (SC,5) = **pen down**. The ms argument delays the next command. `SC,11` / `SC,12` set the up/down rates. `SR` is the servo power timeout.
  - The standard servo is on RB1 (pin 1). The narrow-band **brushless** servo is on **pin 2** with `SC,8,1`.
  - Setup traces captured from the official Python API (thi-ng/umbrella discussion #396):
    - standard: `SC,8,8 SC,4,20641 SC,5,15248 SC,11,1618 SC,12,1079`, pen delays about 146 ms up and 130 ms down
    - brushless: `SC,8,1 SC,4,9720 SC,5,7560 SC,11,231 SC,12,154`, about 61 ms up and 59 ms down
  - Those numbers fit **standard range 9855–27831** and **brushless range 5400–12600**, with up at 60% and down at 30%. Store pen heights as a percentage of the range.
- Travel presets (AxiDraw, from the pyaxidraw defaults): V3 / SE-A4 300×218 mm, V3/A3 and SE/A3 430×297, V3 XLX 595×218, MiniKit 160×101.6, SE/A1 864×594, SE/A2 594×432.
  - **NextDraw travel is not verified.** Let users set it, or confirm it from Bantam Tools docs.
  - Clamp all moves to the travel limits (there are no end stops).

## Design (agreed in principle, not yet coded)
1. **usb host CDC** (`ebb_usb`): use the raw `usb/usb_host.h` API (part of IDF, available under Arduino-ESP32). Enumerate the device (EBB VID 0x04D8 / PID 0xFD92; check iDraw IDs), claim the data interface's bulk IN/OUT endpoints, send SET_CONTROL_LINE_STATE (DTR), keep an IN transfer always pending, and feed lines into a buffer. Hot-plug must work.
2. **ebb**: send a command and wait for its reply, with per-command reply rules and timeouts. On connect run `V`, then the servo profile setup, then `EM,1,1`, then `CU,4,n` if the firmware is 3.x.
3. **gcode**: G0/G1/G4/G10 L20/G20/G21/G90/G91/G92/G53, M18/M84 and `$MD` (motors off: "park the carriage at home", and the next enable re-zeroes). Map **Z to pen**: Z ≤ 0 is down, Z ≥ pen-up Z (5) is up. Map anything in between linearly so Z jogging tunes pen height. For in-between positions, retarget the SC slot the pen isn't using, but only once the FIFO is empty.
4. **planner**: a lookahead buffer (GRBL junction deviation, backward and forward pass). The slicer is an online integrator: every slice of about 20 ms, v_allowed = min(vmax, sqrt(v_exit² + 2a·remaining)) and v accelerates toward it. A slice can span several tiny blocks (it emits a chord to the end point). Emit `XM,dur,A,B`, carrying step remainders so position never drifts. If a slice breaks the 25 kHz limit, stretch its duration. A **feed hold** decelerates in the same integrator. Pen events and dwells are barriers that force v = 0. Use separate pen-up and pen-down speeds and accelerations (defaults: about 220 mm/s max, 1000/2000 mm/s²).
5. **protocol layer** (modelled on MachineSim): an inbox, per-client oks, status reports from the last `QS` (polled between moves about every 100 ms), the job runner reading from LittleFS (later an SD card) with `SD:` percent, and Alarm + `[MSG:...]` when the EBB is unplugged or motor power is lost.
   - Jog cancel 0x85: for v1, `ES` then `QS` to resync. Smooth decel is better if time allows.
6. **web**: ESP800, /command, /upload. A setup page with Wi-Fi, model preset, servo type, pen up/down %, speeds and accels, steps/mm, X/Y invert and a test pen up/down button, stored in Preferences.
   - If no Wi-Fi is configured, run an access point `terraLink-XXXX` (the dial can join it directly). mDNS `terralink`.

## Hardware to check (nothing tested yet)
- The ESP32-S3 board's native USB must **supply 5 V on VBUS** in host mode. On a DevKitC-1 that means the USB-OTG jumper or pads. Check whether the EBB needs VBUS from the host when its own power is plugged in.
- Ed has a spare ESP32 DevKitC (not S3; no USB host). He'll probably need an S3 board with OTG.

## Rules
- Don't commit or push without asking Ed. The shell on his machine can't delete files without permission.
- In terraDial product copy, never name the board maker (Waveshare/Elecrow). Keep FluidNC out of promo videos. Ed doesn't offer setup help for non-terraPen machines, so docs must be good enough to stand alone.
- Build both terraDial envs if you touch it (`crowpanel-1_28-rotary`, `waveshare-knob-1_8`).

## Suggested order
1. Scaffold terraLink. Get USB host enumeration and `V` working first; that is the riskiest part, so prove it on hardware with Ed.
2. EBB layer: pen up/down and a single XM move.
3. Protocol layer: get terraDial connecting, showing status, jogging and pen.
4. Planner with spirograph streaming, then stored jobs and uploads.
5. Setup page, model presets, docs (setup guide and a compatibility list), and Ed's testing on a real AxiDraw and NextDraw.

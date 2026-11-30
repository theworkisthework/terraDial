#pragma once

#include <Arduino.h>
#include <IPAddress.h>
#include <freertos/FreeRTOS.h>
#include <freertos/queue.h>
#include <freertos/semphr.h>
#include "machine_mode.h"
#include "sd_file_list.h"
#include "machine_sim.h"

// Live state parsed out of FluidNC's realtime status reports
// (`<State|MPos:...|WCO:...|FS:...|SD:pct,filename>`). Field meanings and
// the WCO-latching approach are carried over from terraPixel's proven
// parser (warderoid-ctrl/terraPixel, src/main.cpp) -- same math, different
// transport (WebSocket here vs. telnet there).
struct FluidNCStatus
{
    bool connected = false;
    MachineMode mode = MachineMode::Boot;

    bool havePos = false;
    float wposX = 0, wposY = 0, wposZ = 0;
    // Machine position, and the work offset (WCO) last reported -- FluidNC
    // only sends WCO every so often, so it's latched. Bed mesh probing
    // measures heights in machine Z, which no work offset can skew.
    float mposX = 0, mposY = 0, mposZ = 0;
    bool haveWco = false;
    float wcoX = 0, wcoY = 0, wcoZ = 0;

    // -1 when FluidNC isn't reporting an SD job percentage (e.g. not
    // running from SD, or this firmware build doesn't emit the field --
    // see the plan's note on verifying the `SD:` field against your
    // specific FluidNC version).
    float jobPercent = -1;
    // Scrolled rather than truncated on screen, so kept whole (FAT's
    // limit, which is also more than FluidNC can run -- see runPathFits()).
    char jobFilename[256] = {0};

    // True only for a real SD-file job started via runFile() -- distinct
    // from MachineMode::Run, which FluidNC also reports for plain jogging
    // ("Jog" state maps to Run too, see applyState()). ui_nav uses this to
    // gate its auto-navigation to/from Job Progress so a knob jog doesn't
    // get mistaken for a job starting.
    bool jobActive = false;

    // The last thing FluidNC said that wasn't a status report or a bare
    // "ok" -- an "error:N", an "ALARM:N", or an "[MSG:...]". Status reports
    // only carry the *state* (Alarm), never the reason, so without this an
    // intermittent fault is invisible to anyone without a serial cable
    // attached. Shown on the alarm screen.
    char lastMessage[56] = {0};
    uint32_t lastMessageAt = 0;

    // True when lastMessage is an actual failure ("error:N"/"ALARM:N" or a
    // dropped socket) rather than ordinary chatter. Failures are held for a
    // while so later chatter can't bury them -- see noteMessage().
    bool lastFailure = false;

    // Bumped on every websocket drop. A pendant that loses its channel
    // mid-cycle and silently reconnects looks, from the outside, exactly
    // like a machine that alarmed on its own -- this tells the two apart.
    uint16_t disconnects = 0;
};

// THREADING: update() does genuinely blocking work -- mDNS resolution
// (seconds), and WebSocket frame reads that spin until the rest of a
// partially-arrived frame shows up. It therefore runs on main.cpp's
// dedicated networkTask (core 0), NEVER on the UI/LVGL loop, which is what
// used to make the whole panel stutter whenever the plotter was connected.
//
// Everything else here is safe to call from the UI task: the command
// methods only enqueue text for networkTask to transmit (they never touch
// the WebSocket, which is not thread-safe), status() is a plain read of a
// struct networkTask updates, and the file-list accessors take a short
// mutex.
class FluidNCClient
{
public:
    // Call once from setup(), before networkTask starts -- creates the
    // command queue and file-list mutex so UI-thread callers always have
    // somewhere to put commands, even before WiFi is up.
    void initTransport();

    // Call once, after WiFi is connected.
    void begin();

    // UI-thread safe. The FluidNC host setting changed: drop the current
    // connection (if any) and resolve the new host on the next update().
    // Without this the first address found stuck until a reboot.
    void hostChanged() { hostChanged_ = true; }

    // networkTask only. Handles mDNS resolution, (re)connection, draining
    // the outbound command queue, and pumping received frames -- or, in
    // demo mode (demo_mode.h), runs the simulated machine instead. Demo
    // needs no network, so networkTask calls this regardless of Wi-Fi while
    // demo is on or being left (inDemo()).
    void update();
    bool inDemo() const { return demoActive_; }

    const FluidNCStatus &status() const { return status_; }

    // Realtime single-byte commands (sent immediately, no line buffering).
    void requestStatus(); // '?'
    void feedHold();      // '!'
    void resume();        // '~'
    void softReset();     // 0x18

    // Line commands.
    // home() is state-aware: it only unlocks first if the machine is
    // actually alarmed, and then holds the $H back until the unlock has
    // landed. See the comment on the definition for why.
    void home();                                       // $X (if alarmed) then $H
    void jog(char axis, float deltaMm, float feedrate); // $J=G91 G21 <axis><delta> F<feed>
    void clearAlarm();                                  // $X
    // `path` is relative to the SD root, e.g. "drawings/refraction.gcode".
    // Both return false, and send nothing, if the command would be longer
    // than FluidNC accepts -- see runPathFits().
    bool runFile(const char *path);                     // $SD/Run=<path>
    bool deleteFile(const char *path);                  // $SD/Delete=<path>
    bool sendGcodeLine(const char *line);                // arbitrary line (pen macros, etc.); false if dropped

    // A line whose reply can be followed: FluidNC answers every line, in
    // order, with "ok" or "error:N", so counting lines out and replies in
    // pairs each reply with its line. For anything that must not carry on
    // until the machine has accepted a command -- the park sequence won't
    // home until its pen lift is acknowledged, because a typo in the
    // (user-editable) pen-up command gets error:N while the machine sits
    // Idle, which looked exactly like a lift that had finished.
    //
    // One line is tracked at a time; tracking a new one supersedes the old,
    // which then reads Lost. Lost also covers a line that never left (not
    // connected) or whose reply can't arrive (the connection dropped, or
    // demo mode switched over). If another client's replies ever reached
    // this channel the count would drift -- FluidNC answers each channel
    // separately, so they don't, and a drift that loses replies only ever
    // leaves a line Pending, i.e. the caller times out.
    enum class AckState : uint8_t { Pending, Ok, Error, Lost };
    uint32_t sendGcodeLineTracked(const char *line);     // ticket, or 0 if dropped
    AckState ackState(uint32_t ticket) const;

    // FluidNC reads a command into a 255-byte buffer (Channel::maxLine,
    // v4.0.3), so the longest line it accepts is 254 characters. A longer
    // one would be cut short and run or delete a different path -- or
    // nothing -- so it's refused instead.
    static const size_t MAX_COMMAND_LEN = 254;
    static bool runPathFits(const char *path);

    // SD file listing, one folder at a time. requestFileList() asks the
    // network task to fetch `dir` (relative to the SD root, no leading or
    // trailing slash; "" is the root) over HTTP -- see SdFileList. Poll
    // fileListReady() and call clearFileListReady() once you've read the
    // results via fileListCount()/fileListEntry(). Only files with a
    // recognized G-code extension are kept, plus folders.
    void requestFileList(const char *dir);
    bool fileListReady() const;
    void clearFileListReady();
    int fileListCount() const;
    // Whether the ready list came from a failed fetch rather than a folder
    // with nothing runnable in it.
    bool fileListFailed() const;
    // The folder the ready list is from (it can trail the latest request).
    void fileListDir(char *out, size_t outSize) const;
    // Copies entry i into out; returns false if i is out of range. Copies
    // rather than returning a reference because networkTask may rewrite the
    // underlying array the moment the mutex is released.
    bool fileListEntry(int i, FluidNCFileEntry &out) const;
    // True while a requested listing is being held back because the machine
    // is busy (see listingUnsafe()). The request stays pending and runs once
    // the job ends.
    bool fileListHeld() const { return fileListRequested_ && listingUnsafe(); }

    // Writes a small text file to the SD card root (POST /upload, the same
    // multipart form terraForge sends). UI-thread safe: the request is
    // handed to networkTask; follow it with uploadState(). Starting another
    // supersedes one not yet sent. False if one is already being sent.
    enum class UploadState : uint8_t { None, Pending, Ok, Failed };
    bool requestSdUpload(const char *name, const String &content);
    UploadState uploadState() const { return uploadState_; }

    // A small text GET from FluidNC's web server -- `path` is everything
    // after the host, e.g. "/sd/commissioning/commissioning_plan.json" or
    // a folder listing, "/upload?path=/commissioning". Up to FETCH_MAX
    // bytes. Handed to networkTask and held while the machine is busy, like
    // a listing; follow it with fetchState(), then takeFetchedText(). A new
    // request supersedes one not yet sent; false if one is being sent.
    static const size_t FETCH_MAX = 16384;
    bool requestHttpText(const char *path);
    UploadState fetchState() const { return fetchState_; } // same four states as an upload
    bool takeFetchedText(String &out);

    // Whether the dial itself asked for the current feed hold ('!' sent
    // since the last '~' or reset). A Hold the dial didn't ask for came
    // from the job (M0), the machine, or another client.
    bool holdRequested() const { return holdRequested_; }

    // Tags a running job announces in (MSG,...) comments -- the
    // commissioning plot's TPSTAGE:i:N:event and TPPEN:n:NAME:#rrggbb (see
    // tools/commissioning). Kept apart from lastMessage, which is 56 chars
    // and filtered for the alarm screen. tpTagSeq() counts tags received;
    // tpTag(seq, ...) copies tag number `seq` (1-based) while it's still in
    // the last TP_TAG_SLOTS, and returns false once it has been overwritten.
    static const int TP_TAG_SLOTS = 8;
    static const size_t TP_TAG_LEN = 48;
    uint32_t tpTagSeq() const { return tpTagSeq_; }

    // Diagnostics: lines sent and replies counted on this connection, the
    // tracked line's reply number, and the raw status report last seen.
    String channelCounts() const
    {
        return "sent " + String(linesSent_) + " acks " + String(acksReceived_) + " tracked #" +
               String(trackedAckIndex_) + (trackedPending_ ? " pending" : "") + " | " + String(lastReport_);
    }
    bool tpTag(uint32_t seq, char *out, size_t outSize) const;

    // Internal: bridges the C-style WebSocketsClient event callback back
    // into this instance. Public only because the trampoline needs it;
    // not part of the intended API surface.
    void onWsEvent(uint8_t type, uint8_t *payload, size_t length);

private:
    FluidNCStatus status_;

    // Demo mode: the simulated machine stands in for the WebSocket, and
    // its lines go through handleLine() like a real machine's.
    MachineSim sim_;
    bool demoActive_ = false;
    void enterDemo();
    void leaveDemo();
    void demoUpdate();
    static void simSink(void *ctx, char *line);

    bool wsBegun_ = false;
    volatile bool hostChanged_ = false; // set by the UI task, consumed by networkTask
    uint32_t lastResolveAttempt_ = 0;
    IPAddress resolvedIp_;
    // FluidNC's HTTP port (80 unless the host setting names another), and
    // the WebSocket port, which depends on the firmware: 4.x serves the
    // socket on the HTTP port, 3.x on a separate port 81. See
    // probeWsPort().
    uint16_t httpPort_ = 80;
    uint16_t wsPort_ = 80;
    // True when neither the probe nor a version heuristic could say which
    // port the socket is on. update() then alternates between the HTTP
    // port and 81 until one connects.
    bool wsPortGuessed_ = false;
    uint32_t wsBeganAt_ = 0;
    volatile bool fileListRequested_ = false; // set by the UI task, fetched by networkTask
    char fileListDir_[SD_DIR_MAX] = "";       // the folder to fetch; guarded by fileMutex_

    // Listing the SD card over HTTP mid-job makes FluidNC 4.0.x drop every
    // connection, and the job with it (terraForge #170). So no listing
    // while the machine is running, held or at an open door, or in the
    // moment after connecting before the first status report says which.
    bool listingUnsafe() const;
    // Last time a status report said Run, Jog, Hold or Door. A plot goes
    // Idle briefly at every pen move, so one Idle report doesn't mean the
    // job is over: listing waits for JOB_GAP_MS of nothing busy.
    uint32_t lastBusyAt_ = 0;
    bool everBusy_ = false;
    uint32_t wsConnectedAt_ = 0;
    static const uint32_t FIRST_STATUS_WAIT_MS = 2000;
    bool listHoldLogged_ = false;

    // A pending SD upload; name and body guarded by fileMutex_.
    volatile UploadState uploadState_ = UploadState::None;
    volatile bool uploadSending_ = false;
    char uploadName_[64] = "";
    String uploadBody_;
    void serviceUpload();
    bool postSdFile(const char *name, const String &content);

    // A pending GET; path and body guarded by fileMutex_.
    volatile UploadState fetchState_ = UploadState::None;
    volatile bool fetchSending_ = false;
    char fetchPath_[128] = "";
    String fetchBody_;
    void serviceFetch();
    bool httpGetText(const char *path, String &out);

    volatile bool holdRequested_ = false;

    // Written by networkTask only: the slot first, then the count, so a
    // reader that sees the count also sees the slot.
    char tpTags_[TP_TAG_SLOTS][TP_TAG_LEN];
    volatile uint32_t tpTagSeq_ = 0;
    bool noteTpTag(const char *line);

    // Room for a status report carrying a full-length job path in its SD:
    // field, on top of the position and feed fields.
    char lineBuf_[512];
    char lastReport_[160] = ""; // diagnostics only
    size_t lineLen_ = 0;

    // Deferred half of home(): $X goes out immediately, $H waits for
    // FluidNC to actually leave Alarm (or for the timeout below).
    bool homePending_ = false;
    uint32_t homeRequestedAt_ = 0;
    static const uint32_t UNLOCK_SETTLE_MS = 150;
    static const uint32_t UNLOCK_TIMEOUT_MS = 2000;

    uint32_t runStartedAt_ = 0;
    uint32_t doneAt_ = 0;
    static const uint32_t MIN_JOB_MS = 5000;
    static const uint32_t CELEBRATE_MS = 12000;

    // A plot from SD goes Idle for a moment at every pen lift and drop (the
    // planner drains while the pen moves), several times a second. So once
    // a job is running, Idle only ends it after JOB_GAP_MS of nothing else.
    bool jobIdling_ = false;
    uint32_t jobIdleSince_ = 0;

    // FluidNC 4.1.1 runs the after_homing macro (G0 X0 Y0 on the terraPen)
    // as a file job, and keeps reporting Run with SD:100.00,after_homing
    // long after the move has finished -- 40s and counting, seen on the
    // A2X. Everything that homes then waits for Idle (spirograph, Park, bed
    // mesh, commissioning) and hung on "Homing...". So once the head has
    // sat still for MACRO_SETTLE_MS inside that macro, its Run counts as
    // Idle. The macro is never counted as a print job either.
    bool macroSettled_ = false;
    uint32_t macroStillSince_ = 0;
    float macroPos_[3] = {0, 0, 0};
    static const uint32_t MACRO_SETTLE_MS = 1000;
    void watchAfterHoming();
    static const uint32_t JOB_GAP_MS = 3000;

    SdFileList sdFiles_;

    // Outbound command plumbing. UI-thread callers enqueue; networkTask
    // dequeues and transmits. `raw` distinguishes realtime single bytes
    // ('?', '!', 0x18, 0x85) from newline-terminated line commands.
    struct OutCmd
    {
        bool raw;
        uint32_t ticket; // non-zero: a tracked line, see sendGcodeLineTracked()
        uint32_t epoch;  // channelEpoch_ when queued -- see newChannel()
        char text[MAX_COMMAND_LEN + 1];
    };
    static const int CMD_QUEUE_DEPTH = 12;
    QueueHandle_t cmdQueue_ = nullptr;
    mutable SemaphoreHandle_t fileMutex_ = nullptr;

    // Filters what FluidNC says down to what's worth showing on a 240px
    // screen, and keeps failures from being buried by chatter.
    void noteMessage(const char *line);
    static const uint32_t FAILURE_STICKY_MS = 20000;

    // False if the command was dropped (too long, queue full, or no
    // transport yet) -- most callers can ignore it, but anything that acts
    // on a command having been sent (the park sequence's pen lift) can't.
    bool enqueue(bool raw, const char *text, uint32_t ticket = 0);

    // Reply tracking (see sendGcodeLineTracked). networkTask only, except
    // nextTicket_ (UI task only) and trackedAck_, written by networkTask and
    // read by the UI task as a single word -- the tracked ticket << 2 | its
    // AckState -- so a reader can never pair one ticket with another's state.
    uint32_t linesSent_ = 0;
    uint32_t acksReceived_ = 0;
    uint32_t trackedTicket_ = 0;
    uint32_t trackedAckIndex_ = 0; // which reply, counting from the connection's first, is the tracked line's
    bool trackedPending_ = false;
    uint32_t nextTicket_ = 0;
    volatile uint32_t trackedAck_ = 0;
    void publishAck(uint32_t ticket, AckState st) { trackedAck_ = (ticket << 2) | (uint32_t)st; }
    void trackSent(uint32_t ticket, bool sent);
    void noteAck(bool ok);
    // Bumped by newChannel() whenever what's on the other end of the queue
    // changes: a websocket connect or drop, or demo mode switching on or
    // off. Written by networkTask, read by enqueue() on either task.
    volatile uint32_t channelEpoch_ = 0;
    void newChannel();
    bool staleLine(const OutCmd &cmd);
    void drainCommandQueue();
    void servicePendingHome();

    bool resolveHost();
    uint16_t probeWsPort();
    void openSocket();
    void fetchFileList();
    void endLine();
    void sendRaw(const char *s);
    bool sendLine(const String &line);
    void ingest(const char *data, size_t len);
    void handleLine(char *line);
    void applyState(const char *state);
};

extern FluidNCClient fluidNC;

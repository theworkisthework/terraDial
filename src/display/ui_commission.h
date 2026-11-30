#pragma once
#include <lvgl.h>
#include <stdint.h>

// The A2X commissioning plot (tools/commissioning): a job that homes the
// machine several times and stops twice for a pen change, writing each
// event onto the paper so homing repeatability and pen-to-pen registration
// can be read off it. This screen runs it and walks the operator through it.
//
// Opened from Settings > Machine > Commissioning. It looks for
// /commissioning/commissioning_full.gcode and commissioning_plan.json on the
// SD card, says what to load, and starts the job. While it runs, a ring of
// stages round the edge shows which event the job is on, each in its pen's
// colour. When the job stops at a pen change (M0), the screen wakes, the
// LED ring strobes in the next pen's colour and the panel asks for that pen
// until someone resumes it -- two clicks, and the knob never moves anything.
//
// The job says where it is in (MSG,TPSTAGE...) and (MSG,TPPEN...) comments.
// If those never reach the dial, it follows the plan instead: homing cycles
// and unexplained holds in order, and the SD percentage against each
// stage's byte offset.
//
// Like Park and bed mesh, the run is followed from the main loop
// (uiCommissionUpdate), so looking at another screen doesn't lose it.
lv_obj_t *uiCommissionCreate();
void uiCommissionOnShow();
void uiCommissionUpdate();

// Knob. Turning does nothing on purpose: at a pen change the head is parked,
// and a nudge would spoil the registration being measured. A click is the
// screen's main button (start, pause/resume, or the two-click resume at a
// pen change).
void uiCommissionHandleRotate(int32_t delta);
void uiCommissionHandleClick();

// A commissioning run is going -- the job belongs to this screen rather
// than Job Progress, and other macros must not start over it.
bool uiCommissionActive();

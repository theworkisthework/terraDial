#pragma once
#include <lvgl.h>
#include <stdint.h>

// Bed mesh calibration: terraForge's bed-mesh wizard on the knob.
//
// Homes, checks X0 Y0 is at home, then visits each point of an N x N grid
// across the bed (Settings > Machine > Bed mesh) in an S along the rows.
// At each one you turn the knob to bring the pen down until it just touches
// the paper, and click to record. The heights are machine Z relative to the
// first point, exactly as terraForge measures them, and are saved to the
// SD card as /bedmesh.json in terraForge's BedMesh format, for terraForge
// to load into the machine profile and apply when it writes G-code.
//
// Opened from Settings > Machine. Like Park, the sequence runs from the
// main loop (uiBedMeshUpdate), so stepping away from the screen mid-way
// doesn't abandon it -- coming back carries on where it was.
lv_obj_t *uiBedMeshCreate();
void uiBedMeshOnShow();
void uiBedMeshUpdate();

// Knob: turn moves the pen while probing (raw delta, like Jog); click does
// whatever the screen's main button says.
void uiBedMeshHandleRotate(int32_t delta);
void uiBedMeshHandleClick();

// The wizard has the machine homing or moving, or is waiting on the user
// at a point -- for other macros to refuse to start over it.
bool uiBedMeshActive();

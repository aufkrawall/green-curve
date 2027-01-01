// SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
// SPDX-License-Identifier: MIT
//
// windows_gui_link.h -- shared memory between the test and the GUI process it
// drives (windows_gui_client_process.cpp, windows_gui_client_driver.h).

#ifndef GREEN_CURVE_TESTS_WINDOWS_GUI_LINK_H
#define GREEN_CURVE_TESTS_WINDOWS_GUI_LINK_H

#if defined(_WIN32)

#include "app_shared.h"

namespace win_gui_link {

// What a user does in the window.
enum Command : LONG {
    CMD_NONE = 0,
    CMD_LOOK,        // nothing; just report the state once the window is idle
    CMD_TEXT,        // a = Field, text
    CMD_POINT,       // a = curve index, text
    CMD_LOCK,        // a = curve index, b = LockMode
    CMD_FAN_MODE,    // a = mode
    CMD_FAN_CURVE,   // curve, through the dialog
    CMD_ADVANCED,    // a = AdvancedField, text, through the dialog
    CMD_CLICK,       // a = control id
    CMD_SLOT,        // a = profile slot, selected in the list
    CMD_GPU,         // a = adapter index, chosen in the selector
    CMD_TIMER,       // a = timer id, the timer's message arrives
    CMD_FORMATS,     // every profile form through the window's own reader and writer
    CMD_QUIT,
};
enum Field : LONG { FIELD_OFFSET, FIELD_EXCLUDE, FIELD_MEMORY, FIELD_POWER, FIELD_FAN };
enum AdvancedField : LONG { ADVANCED_XBAR, ADVANCED_SYS, ADVANCED_VIDEO };

enum Fault : LONG {
    FAULT_NONE = 0,
    FAULT_REFUSE_CONNECT,   // the service is not reachable
    FAULT_BREAK_REQUEST,    // half a request, then the connection breaks
    FAULT_LOSE_RESPONSE,    // handled, connection closed without an answer
    FAULT_CUT_RESPONSE,     // handled, half an answer
    FAULT_SILENT_RESPONSE,  // handled, no answer before the deadline
};

struct Link {
    // Test -> GUI, valid while the command event is set.
    LONG command;
    LONG a, b;
    LONG answerNo;      // answer Yes/No questions with No
    LONG waitForIdle;   // 0: report right after the action, work still running
    char text[32];
    FanCurveConfig curve;
    // The next `faultExchanges` requests that are not plain state reads.
    volatile LONG fault, faultExchanges;
    DWORD servicePid;
    WCHAR pipeName[96];
    WCHAR userFolder[MAX_PATH];

    // GUI -> test, valid once the done event is set.
    LONG accepted;      // the control existed, was enabled and took the value
    LONG ready, dirty, busy, detached;
    LONG selectedSlot, editorSlot;
    LONG shownBus;      // PCI bus of the GPU the window shows
    LONG boxes;         // message boxes shown so far
    char box[512];      // the last one
    char status[256];
    char captureError[256];
    char serviceError[256];     // why the window considers the service broken
    char fields[5][24];         // what stands in the Field edit boxes
    LONG fieldEnabled[5];
    LONG fanModeShown, fanCurveEnabled;
    LONG pointShown[128];       // MHz in the box of each curve point, 0 without one
    LONG foreignPoints;         // boxes seen so far with a point drafted for another GPU
    LONG shownValid;
    DesiredSettings shown;      // everything the editor would save
    LONG activeValid;
    DesiredSettings active;     // what the GUI believes the service runs
    ControlState control;
    ServiceFanFault fanFault;
    volatile LONG mutationsSent;      // complete APPLY/RESET requests on the pipe
    volatile LONG exchanges;
    volatile LONG holdMutations;      // the worker waits before it sends one
    LONG sentCommands[16];            // SERVICE_CMD_* of the last mutations, by count % 16
    ServiceRequest lastMutation;
    char note[512];     // why CMD_FORMATS failed
    LONG blockedCalls;  // OS side effects the shims refused
    LONG notOffered;    // controls the test wanted to use and could not
    char blocked[128];  // the last of either
};

}  // namespace win_gui_link

#endif  // _WIN32
#endif  // GREEN_CURVE_TESTS_WINDOWS_GUI_LINK_H

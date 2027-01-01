/*
  Copyright 2009, Ifcaro, Volca
  Licenced under Academic Free License version 3.0
  Review OpenUsbLd README & LICENSE files for further details.
*/

#include "include/opl.h"
#include "include/pad.h"
#include "include/ioman.h"
#include <libpad.h>
#include <timer.h>
#include <time.h>

#ifdef PADEMU
#include <libds34bt.h>
#include <libds34usb.h>
#endif

// USB Controller support
#define USB_CONTROLLER_MAX  2
#define USB_HID_REPORT_SIZE 64

// USB Controller button mapping (standard HID usage page)
typedef enum {
    USB_BTN_NONE = 0,
    USB_BTN_A = 1,      // Cross / A
    USB_BTN_B = 2,      // Circle / B
    USB_BTN_X = 3,      // Square / X
    USB_BTN_Y = 4,      // Triangle / Y
    USB_BTN_LB = 5,     // L1 / LB
    USB_BTN_RB = 6,     // R1 / RB
    USB_BTN_LT = 7,     // L2 / LT
    USB_BTN_RT = 8,     // R2 / RT
    USB_BTN_BACK = 9,   // Select / Back
    USB_BTN_START = 10, // Start
    USB_BTN_L3 = 11,    // L3
    USB_BTN_R3 = 12,    // R3
    USB_BTN_HOME = 13,  // Home / PS / Guide
    USB_BTN_UP = 14,    // D-Pad Up
    USB_BTN_DOWN = 15,  // D-Pad Down
    USB_BTN_LEFT = 16,  // D-Pad Left
    USB_BTN_RIGHT = 17, // D-Pad Right
} usb_button_t;

struct usb_controller_t
{
    int connected;
    int port;
    int vendor_id;
    int product_id;
    int type; // 0=Auto, 1=Xbox, 2=PlayStation, 3=Generic
    u32 buttons;
    u32 old_buttons;
    int lx, ly; // Left analog (-128 to 127)
    int rx, ry; // Right analog (-128 to 127)
    int deadzone;
    int rumble_enabled;
};

static struct usb_controller_t usb_controllers[USB_CONTROLLER_MAX];
static int usb_controller_count = 0;

#define MAX_PADS 4

// Cpu ticks per one milisecond
#define CLOCKS_PER_MILISEC 147456

// 200 ms per repeat
#define DEFAULT_PAD_DELAY 200

struct pad_data_t
{
    int port, slot;
    int state;
    u32 paddata;
    u32 oldpaddata;
    struct padButtonStatus buttons;

    // pad_dma_buf is provided by the user, one buf for each pad
    // contains the pad's current state
    char padBuf[256] __attribute__((aligned(64)));

    char actAlign[6];
    int actuators;
};

/// current time in miliseconds (last update time)
static u32 curtime = 0;
static u32 time_since_last = 0;

static unsigned short pad_count;
static struct pad_data_t pad_data[MAX_PADS];

// gathered pad data
static u32 paddata;
static u32 oldpaddata;

static int delaycnt[16];
static int paddelay[16];

// KEY_ to PAD_ conversion table
static const int keyToPad[17] = {
    -1,
    PAD_LEFT,
    PAD_DOWN,
    PAD_RIGHT,
    PAD_UP,
    PAD_START,
    PAD_R3,
    PAD_L3,
    PAD_SELECT,
    PAD_SQUARE,
    PAD_CROSS,
    PAD_CIRCLE,
    PAD_TRIANGLE,
    PAD_R1,
    PAD_L1,
    PAD_R2,
    PAD_L2};

/*
 * waitPadReady()
 */
static int waitPadReady(struct pad_data_t *pad)
{
    int state;

    // busy wait for the pad to get ready
    do {
        state = padGetState(pad->port, pad->slot);
    } while ((state != PAD_STATE_STABLE) && (state != PAD_STATE_FINDCTP1) && (state != PAD_STATE_DISCONN));

    return state;
};

static int initializePad(struct pad_data_t *pad)
{
    int tmp;
    int modes;
    int i;

    LOG("PAD initializing pad %d,%d\n", pad->port, pad->slot);

    // is there any device connected to that port?
    if (waitPadReady(pad) == PAD_STATE_DISCONN) {
        LOG("PAD pad %d,%d not connected.\n", pad->port, pad->slot);
        return 1; // nope, don't waste your time here!
    }

    // How many different modes can this device operate in?
    // i.e. get # entrys in the modetable
    modes = padInfoMode(pad->port, pad->slot, PAD_MODETABLE, -1);
    LOG("PAD The device has %d modes: ", modes);

    if (modes > 0) {
        LOG("( ");

        for (i = 0; i < modes; i++) {
            tmp = padInfoMode(pad->port, pad->slot, PAD_MODETABLE, i);
            LOG("%d ", tmp);
        }

        LOG(")\n");
    }

    tmp = padInfoMode(pad->port, pad->slot, PAD_MODECURID, 0);
    LOG("PAD It is currently using mode %d\n", tmp);

    // If modes == 0, this is not a Dual shock controller
    // (it has no actuator engines)
    if (modes == 0) {
        LOG("PAD This is a digital controller?\n");
        return 1;
    }

    // Verify that the controller has a DUAL SHOCK mode
    i = 0;
    do {
        if (padInfoMode(pad->port, pad->slot, PAD_MODETABLE, i) == PAD_TYPE_DUALSHOCK)
            break;
        i++;
    } while (i < modes);

    if (i >= modes) {
        LOG("PAD This is no Dual Shock controller\n");
        return 1;
    }

    // If ExId != 0x0 => This controller has actuator engines
    // This check should always pass if the Dual Shock test above passed
    tmp = padInfoMode(pad->port, pad->slot, PAD_MODECUREXID, 0);
    if (tmp == 0) {
        LOG("PAD This is no Dual Shock controller??\n");
        return 1;
    }

    LOG("PAD Enabling dual shock functions\n");

    // When using MMODE_LOCK, user cant change mode with Select button
    padSetMainMode(pad->port, pad->slot, PAD_MMODE_DUALSHOCK, PAD_MMODE_LOCK);

    waitPadReady(pad);
    tmp = padInfoPressMode(pad->port, pad->slot);
    LOG("PAD infoPressMode: %d\n", tmp);

    waitPadReady(pad);
    tmp = padEnterPressMode(pad->port, pad->slot);
    LOG("PAD enterPressMode: %d\n", tmp);

    waitPadReady(pad);
    pad->actuators = padInfoAct(pad->port, pad->slot, -1, 0);
    LOG("PAD # of actuators: %d\n", pad->actuators);

    if (pad->actuators != 0) {
        pad->actAlign[0] = 0; // Enable small engine
        pad->actAlign[1] = 1; // Enable big engine
        pad->actAlign[2] = 0xff;
        pad->actAlign[3] = 0xff;
        pad->actAlign[4] = 0xff;
        pad->actAlign[5] = 0xff;

        waitPadReady(pad);
        tmp = padSetActAlign(pad->port, pad->slot, pad->actAlign);
        LOG("PAD padSetActAlign: %d\n", tmp);
    } else {
        LOG("PAD Did not find any actuators.\n");
    }

    waitPadReady(pad);

    return 1;
}

static void updatePadState(struct pad_data_t *pad, int state)
{ // To simplify processing, monitor only Disconnected, FindCTP1 & Stable states.
    if ((state == PAD_STATE_DISCONN) || (state == PAD_STATE_STABLE) || (state == PAD_STATE_FINDCTP1))
        pad->state = state;
}

static u32 readLeftJoy(struct pad_data_t *pad, u32 pdata)
{
    u32 padData = pdata;
    int xDeadzone, yDeadzone;

    if ((pad->buttons.mode >> 4) == 0x07) {
        switch (gXSensitivity) {
            case 0:
                xDeadzone = 100;
                break;
            case 1:
                xDeadzone = 80;
                break;
            case 2:
                xDeadzone = 60;
                break;
            default:
                xDeadzone = 80;
        }

        switch (gYSensitivity) {
            case 0:
                yDeadzone = 100;
                break;
            case 1:
                yDeadzone = 80;
                break;
            case 2:
                yDeadzone = 60;
                break;
            default:
                yDeadzone = 80;
        }

        if (pad->buttons.ljoy_h < 127 - xDeadzone)
            padData |= PAD_LEFT;
        else if (pad->buttons.ljoy_h > 127 + xDeadzone)
            padData |= PAD_RIGHT;

        if (pad->buttons.ljoy_v < 127 - yDeadzone)
            padData |= PAD_UP;
        else if (pad->buttons.ljoy_v > 127 + yDeadzone)
            padData |= PAD_DOWN;
    }

    return padData;
}

static int readPad(struct pad_data_t *pad)
{
    int rcode = 0, oldState, newState, ret, padsRead;
    u32 newpdata = 0;

    padsRead = 0;
    oldState = pad->state;
    newState = padGetState(pad->port, pad->slot);
    updatePadState(pad, newState);
    if ((oldState == PAD_STATE_DISCONN) && ((pad->state == PAD_STATE_STABLE) || (pad->state == PAD_STATE_FINDCTP1))) {
        // Pad just connected.
        LOG("PAD pad %d,%d connected\n", pad->port, pad->slot);
        initializePad(pad);
    }
    // The pad may transit from any state to disconnected. So check only for the disconnected state.
    else if ((oldState != PAD_STATE_DISCONN) && (pad->state == PAD_STATE_DISCONN)) {
        LOG("PAD pad %d,%d disconnected\n", pad->port, pad->slot);
    }

    if ((pad->state == PAD_STATE_STABLE) || (pad->state == PAD_STATE_FINDCTP1)) {
        // pad is connected. Read pad button information.
        ret = padRead(pad->port, pad->slot, &pad->buttons); // port, slot, buttons

        if (ret != 0) {
            newpdata = 0xffff ^ pad->buttons.btns;
            padsRead++;
        }
    }

#ifdef PADEMU
    if (ds34bt_get_status(pad->port) & DS34BT_STATE_RUNNING) {
        ret = ds34bt_get_data(pad->port, (u8 *)&pad->buttons.btns);
        ds34bt_set_rumble(pad->port, 0, 0);
        if (ret != 0) {
            newpdata |= 0xffff ^ pad->buttons.btns;
            padsRead++;
        }
    }

    if (ds34usb_get_status(pad->port) & DS34USB_STATE_RUNNING) {
        ret = ds34usb_get_data(pad->port, (u8 *)&pad->buttons.btns);
        ds34usb_set_rumble(pad->port, 0, 0);
        if (ret != 0) {
            newpdata |= 0xffff ^ pad->buttons.btns;
            padsRead++;
        }
    }
#endif
    if (padsRead > 0) {
        if (newpdata != 0x0) // something
            rcode = 1;
        else
            rcode = 0;

        newpdata |= readLeftJoy(pad, newpdata);

        pad->oldpaddata = pad->paddata;
        pad->paddata = newpdata;

        // merge into the global vars
        paddata |= pad->paddata;
    }

    return rcode;
}

// USB Controller functions
static void usbControllerInit(void)
{
    if (!gUSBControllerEnable) {
        return;
    }

    // Initialize USB controllers from config
    for (int i = 0; i < USB_CONTROLLER_MAX; i++) {
        usb_controllers[i].connected = 0;
        // Use configured port (0 = Port 1, 1 = Port 2)
        // For manual configuration, use the selected port for first controller
        if (i == 0) {
            usb_controllers[i].port = gUSBControllerPort;
        } else {
            usb_controllers[i].port = i;
        }
        usb_controllers[i].vendor_id = gUSBControllerVendorID;
        usb_controllers[i].product_id = gUSBControllerProductID;
        usb_controllers[i].type = gUSBControllerType;
        usb_controllers[i].deadzone = gUSBControllerDeadzone;
        usb_controllers[i].rumble_enabled = gUSBControllerRumble;
        usb_controllers[i].buttons = 0;
        usb_controllers[i].old_buttons = 0;
        usb_controllers[i].lx = 127;
        usb_controllers[i].ly = 127;
        usb_controllers[i].rx = 127;
        usb_controllers[i].ry = 127;
    }

    // Auto-detect controllers if enabled
    if (gUSBControllerAutoDetect) {
        // This would require a USB HID driver module
        // For now, we'll check if PADEMU has DS3/DS4 USB connected
#ifdef PADEMU
        for (int i = 0; i < 4; i++) {
            if (ds34usb_get_status(i) & DS34USB_STATE_RUNNING) {
                if (usb_controller_count < USB_CONTROLLER_MAX) {
                    usb_controllers[usb_controller_count].connected = 1;
                    usb_controllers[usb_controller_count].port = i;
                    usb_controllers[usb_controller_count].vendor_id = 0x054C;  // Sony
                    usb_controllers[usb_controller_count].product_id = 0x0268; // DS3 or DS4
                    usb_controllers[usb_controller_count].type = 2;            // PlayStation
                    usb_controller_count++;
                }
            }
        }
#endif
    } else {
        // Manual configuration: enable first controller with configured settings
        if (usb_controller_count < USB_CONTROLLER_MAX) {
            usb_controllers[0].connected = 1;
            usb_controllers[0].port = gUSBControllerPort;
            usb_controllers[0].vendor_id = gUSBControllerVendorID;
            usb_controllers[0].product_id = gUSBControllerProductID;
            usb_controllers[0].type = gUSBControllerType;
            usb_controller_count = 1;
        }
    }
}

// Map USB HID button to internal KEY_ value using remap config
static int usbMapButton(int usbBtn, int controllerIndex) __attribute__((unused));
static int usbMapButton(int usbBtn, int controllerIndex)
{
    // Default mapping (PS2 style)
    switch (usbBtn) {
        case USB_BTN_UP:
            return KEY_UP;
        case USB_BTN_DOWN:
            return KEY_DOWN;
        case USB_BTN_LEFT:
            return KEY_LEFT;
        case USB_BTN_RIGHT:
            return KEY_RIGHT;
        case USB_BTN_START:
            return KEY_START;
        case USB_BTN_BACK:
            return KEY_SELECT;
        case USB_BTN_L3:
            return KEY_L3;
        case USB_BTN_R3:
            return KEY_R3;
        case USB_BTN_X:
            return KEY_SQUARE; // Square / X
        case USB_BTN_A:
            return KEY_CROSS; // Cross / A
        case USB_BTN_B:
            return KEY_CIRCLE; // Circle / B
        case USB_BTN_Y:
            return KEY_TRIANGLE; // Triangle / Y
        case USB_BTN_LB:
            return KEY_L1;
        case USB_BTN_RB:
            return KEY_R1;
        case USB_BTN_LT:
            return KEY_L2;
        case USB_BTN_RT:
            return KEY_R2;
        default:
            return -1;
    }
}

// Read USB controller and convert to pad data
static u32 usbControllerRead(int index)
{
    if (index < 0 || index >= USB_CONTROLLER_MAX || !usb_controllers[index].connected) {
        return 0;
    }

    struct usb_controller_t *ctrl = &usb_controllers[index];
    u32 padData = 0;

    // This would read from USB HID device
    // For now, we'll use PADEMU for DS3/DS4 USB
#ifdef PADEMU
    if (ds34usb_get_status(ctrl->port) & DS34USB_STATE_RUNNING) {
        struct padButtonStatus buttons;
        int ret = ds34usb_get_data(ctrl->port, (u8 *)&buttons.btns);
        if (ret != 0) {
            // Convert DS3/DS4 buttons to pad data
            padData = 0xffff ^ buttons.btns;

            // Read analog sticks
            ctrl->lx = buttons.ljoy_h;
            ctrl->ly = buttons.ljoy_v;
            ctrl->rx = buttons.rjoy_h;
            ctrl->ry = buttons.rjoy_v;

            // Handle rumble
            if (ctrl->rumble_enabled) {
                // ds34usb_set_rumble(ctrl->port, small_motor, big_motor);
            }
        }
        return padData;
    }
#endif

    // TODO: Add generic USB HID controller reading here
    // This would require a USB HID driver module

    return padData;
}

// Process USB controller analog sticks
static u32 usbControllerProcessAnalog(int index, u32 padData)
{
    if (index < 0 || index >= USB_CONTROLLER_MAX || !usb_controllers[index].connected) {
        return padData;
    }

    struct usb_controller_t *ctrl = &usb_controllers[index];
    int deadzone = ctrl->deadzone;

    // Left analog stick
    if (ctrl->lx < 127 - deadzone) {
        padData |= PAD_LEFT;
    } else if (ctrl->lx > 127 + deadzone) {
        padData |= PAD_RIGHT;
    }

    if (ctrl->ly < 127 - deadzone) {
        padData |= PAD_UP;
    } else if (ctrl->ly > 127 + deadzone) {
        padData |= PAD_DOWN;
    }

    // Right analog stick (could be mapped to additional buttons)
    // For now, we'll just use left analog for navigation

    return padData;
}

/** Returns delay (in miliseconds) specified for the given key.
 * @param id The button id
 * @param repeat Boolean value specifying if we want initial key delay (0) or the repeat key delay (1)
 * @return the delay to the next key event
 */
static int getKeyDelay(int id, int repeat)
{
    int delay = paddelay[id - 1];

    // if not in repeat, the delay is enlarged
    if (!repeat)
        delay *= 3;

    return delay;
}

/** polling method. Call every frame. */
int readPads()
{
    int i;
    oldpaddata = paddata;
    paddata = 0;

    // in ms.
    u32 newtime = cpu_ticks() / CLOCKS_PER_MILISEC;
    time_since_last = newtime - curtime;
    curtime = newtime;

    int rslt = 0;

    for (i = 0; i < pad_count; ++i) {
        rslt |= readPad(&pad_data[i]);
    }

    // Read USB controllers
    if (gUSBControllerEnable) {
        for (i = 0; i < USB_CONTROLLER_MAX; ++i) {
            if (usb_controllers[i].connected) {
                u32 usbData = usbControllerRead(i);
                if (usbData != 0) {
                    usbData = usbControllerProcessAnalog(i, usbData);
                    paddata |= usbData;
                    rslt = 1;
                }
            }
        }
    }

    for (i = 0; i < 16; ++i) {
        if (getKeyPressed(i + 1))
            delaycnt[i] -= time_since_last;
        else
            delaycnt[i] = getKeyDelay(i + 1, 0);
    }

    return rslt;
}

/** Key getter with key repeats.
 * @param id The button ID
 * @return nonzero if button is being pressed just now
 */
int getKey(int id)
{
    if ((id <= 0) || (id >= 17))
        return 0;

    int kid = id - 1;

    // either the button was not pressed this frame, then reset counter and return
    // or it was, then handle the repetition
    if (getKeyOn(id)) {
        delaycnt[kid] = getKeyDelay(id, 0);
        KeyPressedOnce = 1;
        DisableCron = 1;
        return 1;
    }

    if (!getKeyPressed(id))
        return 0;

    if (delaycnt[kid] <= 0) {
        delaycnt[kid] = getKeyDelay(id, 1);
        KeyPressedOnce = 1;
        DisableCron = 1;
        return 1;
    }

    return 0;
}

/** Detects key-on event. Returns true if the button was not pressed the last frame but is pressed this frame.
 * @param id The button ID
 * @return nonzero if button is being pressed just now
 */
int getKeyOn(int id)
{
    if ((id <= 0) || (id >= 17))
        return 0;

    // old v.s. new pad data
    int keyid = keyToPad[id];

    return (paddata & keyid) && (!(oldpaddata & keyid));
}

/** Detects key-off event. Returns true if the button was pressed the last frame but is not pressed this frame.
 * @param id The button ID
 * @return nonzero if button is being released
 */
int getKeyOff(int id)
{
    if ((id <= 0) || (id >= 17))
        return 0;

    // old v.s. new pad data
    int keyid = keyToPad[id];

    return (!(paddata & keyid)) && (oldpaddata & keyid);
}

/** Returns true (nonzero) if the button is currently pressed
 * @param id The button ID
 * @return nonzero if button is being held
 */
int getKeyPressed(int id)
{
    // old v.s. new pad data
    int keyid = keyToPad[id];

    return (paddata & keyid);
}

/** Sets the delay to wait for button repetition event to occur.
 * @param button The button ID
 * @param btndelay The button delay (in query count)
 */
void setButtonDelay(int button, int btndelay)
{
    if ((button <= 0) || (button >= 17))
        return;

    paddelay[button - 1] = btndelay;
}

int getButtonDelay(int button)
{
    if ((button <= 0) || (button >= 17))
        return 0;

    return paddelay[button - 1];
}

/** Unloads a single pad.
 * @see unloadPads */
static void unloadPad(struct pad_data_t *pad)
{
    padPortClose(pad->port, pad->slot);
}

/** Unloads all pads. Use to terminate the usage of the pads. */
void unloadPads()
{
    int i;

    for (i = 0; i < pad_count; ++i)
        unloadPad(&pad_data[i]);

    padEnd();
}

/** Tries to start a single pad.
 * @param pad The pad data holding structure
 * @return 0 Error, != 0 Ok */
static int startPad(struct pad_data_t *pad)
{
    int newState;

    if (padPortOpen(pad->port, pad->slot, pad->padBuf) == 0) {
        return 0;
    }

    if (!initializePad(pad)) {
        return 0;
    }

    newState = waitPadReady(pad);
    updatePadState(pad, newState);
    return 1;
}

/** Starts all pads.
 * @return Count of dual shock compatible pads. 0 if none present. */
int startPads()
{
    // scan for pads that exist... at least one has to be present
    pad_count = 0;

    int maxports = padGetPortMax();

    int port; // 0 -> Connector 1, 1 -> Connector 2
    int slot; // Always zero if not using multitap

    for (port = 0; port < maxports; ++port) {
        int maxslots = padGetSlotMax(port);

        for (slot = 0; slot < maxslots; ++slot) {

            struct pad_data_t *cpad = &pad_data[pad_count];

            cpad->port = port;
            cpad->slot = slot;
            cpad->state = PAD_STATE_DISCONN;

            if (startPad(cpad))
                ++pad_count;
        }

        if (pad_count >= MAX_PADS)
            break; // enough already!
    }

    int n;
    for (n = 0; n < 16; ++n) {
        delaycnt[n] = DEFAULT_PAD_DELAY;
        paddelay[n] = DEFAULT_PAD_DELAY;
    }

    // Initialize USB controllers
    usbControllerInit();

    return pad_count;
}

void padStoreSettings(int *buffer)
{
    int i;

    for (i = 0; i < 16; i++)
        buffer[i] = paddelay[i];
}


void padRestoreSettings(int *buffer)
{
    int i;

    for (i = 0; i < 16; i++)
        paddelay[i] = buffer[i];
}

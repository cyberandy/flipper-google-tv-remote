// SPDX-License-Identifier: GPL-3.0-only
// Google TV remote for Flipper Zero.
// Structure adapted from flipper-apple-tv-remote by Hanns Kronenberg (GPL-3.0-only):
// https://github.com/KronenbergBN/flipper-apple-tv-remote

#include <furi.h>
#include <furi_hal_bt.h>
#include <furi_hal_version.h>
#include <furi_hal_usb_hid.h>
#include <bt/bt_service/bt.h>
#include <extra_profiles/hid_profile.h>
#include <gui/gui.h>
#include <gui/view_port.h>
#include <infrared_transmit.h>
#include <input/input.h>
#include <storage/storage.h>

#define TAG "GoogleTV"

/* Same HID identity and bond store as the official Bluetooth Remote app, so an
 * existing pairing is reused. No keys are exported, erased or printed. */
#define REMOTE_BOND_DIR  EXT_PATH("apps_data/hid_ble")
#define REMOTE_BOND_PATH REMOTE_BOND_DIR "/.bt_hid.keys"

/* Optional Bluetooth name override, one line of up to 16 characters.
 * Without it the Flipper advertises the stock "Control <flipper name>". */
#define REMOTE_NAME_PATH EXT_PATH("apps_data/google_tv_remote/name.txt")
#define REMOTE_NAME_MAX  (FURI_HAL_VERSION_DEVICE_NAME_LENGTH - 2)
#define AD_TYPE_NAME     0x09

/* Epson projector power, NECext address 83 55 / command 90 6F, taken from the
 * official firmware's projector.ir library. Epson asks for a second press to
 * confirm power off, exactly like its own remote. */
#define EPSON_IR_ADDRESS 0x5583
#define EPSON_IR_COMMAND 0x6F90

/* Google TV only lists Bluetooth accessories whose class is keyboard, remote
 * or similar. For LE devices Android derives that class from the Appearance
 * field in the advertisement, which the firmware's HID advertisement lacks.
 * The extra beacon re-advertises the same address with Appearance = keyboard. */
#define GAP_APPEARANCE_HID_KEYBOARD 0x03C1
#define HID_SERVICE_UUID            0x1812

#define PULSE_MS         60
#define POWER_PULSE_MS   600
#define MENU_ROWS        4
#define HOLD_LOST_MS     600
/* Epson shows "Power off?" after the first press and needs a second one. */
#define EPSON_CONFIRM_MS 1500

typedef enum {
    ActionHome,
    ActionVolumeUp,
    ActionVolumeDown,
    ActionMute,
    ActionPlayPause,
    ActionSearch,
    ActionProjectorOn,
    ActionProjectorOff,
    ActionTvPower,
    ActionClose,
    ActionExit,
    ActionCount,
} Action;

static const char* const action_labels[ActionCount] = {
    "Home",
    "Volume +",
    "Volume -",
    "Mute",
    "Play / Pause",
    "Search / Assistant",
    "Projector on (IR)",
    "Projector off (IR)",
    "Google TV power",
    "Back to remote",
    "Exit app",
};

typedef struct {
    bool connected;
    bool failed;
    bool menu;
    uint8_t action;
    uint8_t held;
    const char* toast;
} RemoteScreen;

typedef struct {
    Gui* gui;
    Bt* bt;
    ViewPort* view_port;
    FuriMessageQueue* input;
    FuriMutex* lock;
    FuriHalBleProfileBase* profile;
    RemoteScreen screen;
    uint32_t held_seen[InputKeyMAX];
    uint32_t toast_until;
    bool beacon_ok;
    bool beacon_on;
} Remote;

static char remote_name[REMOTE_NAME_MAX + 1];

static void remote_name_load(Storage* storage) {
    File* file = storage_file_alloc(storage);
    if(storage_file_open(file, REMOTE_NAME_PATH, FSAM_READ, FSOM_OPEN_EXISTING)) {
        char buf[REMOTE_NAME_MAX + 1] = {0};
        size_t len = storage_file_read(file, buf, REMOTE_NAME_MAX);
        size_t out = 0;
        for(size_t i = 0; i < len && buf[i] != '\n' && buf[i] != '\r'; i++) {
            if(buf[i] >= 0x20 && buf[i] < 0x7F) remote_name[out++] = buf[i];
        }
        while(out && remote_name[out - 1] == ' ')
            out--;
        remote_name[out] = '\0';
    }
    storage_file_close(file);
    storage_file_free(file);
}

/* Wraps the stock HID profile and only changes its advertised name. The HID
 * code tags its instance with ble_profile_hid, so its own checks still pass. */
static FuriHalBleProfileBase* remote_profile_start(FuriHalBleProfileParams params) {
    return ble_profile_hid->start(params);
}

static void remote_profile_stop(FuriHalBleProfileBase* profile) {
    ble_profile_hid->stop(profile);
}

static void remote_profile_gap_config(GapConfig* config, FuriHalBleProfileParams params) {
    ble_profile_hid->get_gap_config(config, params);
    if(remote_name[0]) {
        memset(config->adv_name, 0, sizeof(config->adv_name));
        config->adv_name[0] = AD_TYPE_NAME;
        strlcpy(config->adv_name + 1, remote_name, sizeof(config->adv_name) - 1);
    }
}

static const FuriHalBleProfileTemplate remote_profile = {
    .start = remote_profile_start,
    .stop = remote_profile_stop,
    .get_gap_config = remote_profile_gap_config,
};

static void remote_arrow(Canvas* canvas, int cx, int cy, InputKey key) {
    int dx = 0, dy = 0;
    switch(key) {
    case InputKeyUp:
        dy = -1;
        break;
    case InputKeyDown:
        dy = 1;
        break;
    case InputKeyLeft:
        dx = -1;
        break;
    case InputKeyRight:
        dx = 1;
        break;
    default:
        canvas_draw_str_aligned(canvas, cx, cy, AlignCenter, AlignCenter, "OK");
        return;
    }
    /* Shaft from tail to tip, then two barbs back from the tip. */
    const int tx = cx + 3 * dx, ty = cy + 3 * dy;
    canvas_draw_line(canvas, cx - 3 * dx, cy - 3 * dy, tx, ty);
    canvas_draw_line(canvas, tx, ty, tx - 3 * dx - 3 * dy, ty - 3 * dy - 3 * dx);
    canvas_draw_line(canvas, tx, ty, tx - 3 * dx + 3 * dy, ty - 3 * dy + 3 * dx);
}

static void remote_button(Canvas* canvas, int x, int y, InputKey key, bool selected) {
    if(selected) {
        canvas_draw_rbox(canvas, x, y, 20, 12, 2);
        canvas_set_color(canvas, ColorWhite);
    } else {
        canvas_draw_rframe(canvas, x, y, 20, 12, 2);
    }
    remote_arrow(canvas, x + 10, y + 6, key);
    canvas_set_color(canvas, ColorBlack);
}

static void remote_draw(Canvas* canvas, void* context) {
    Remote* app = context;
    furi_mutex_acquire(app->lock, FuriWaitForever);
    RemoteScreen screen = app->screen;
    furi_mutex_release(app->lock);

    canvas_clear(canvas);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 2, 10, "Google TV");
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(
        canvas, 126, 10, AlignRight, AlignBottom, screen.connected ? "Connected" : "Waiting...");
    canvas_draw_line(canvas, 0, 13, 127, 13);

    if(screen.menu) {
        uint8_t first = 0;
        if(screen.action >= MENU_ROWS) first = screen.action - MENU_ROWS + 1;
        for(uint8_t row = 0; row < MENU_ROWS; row++) {
            const uint8_t i = first + row;
            const int y = 16 + row * 10;
            if(screen.action == i) {
                canvas_draw_box(canvas, 1, y - 1, 122, 10);
                canvas_set_color(canvas, ColorWhite);
            }
            canvas_draw_str(canvas, 5, y + 7, action_labels[i]);
            canvas_set_color(canvas, ColorBlack);
        }
        /* Scroll bar */
        const int bar = 40 * MENU_ROWS / ActionCount;
        const int top = 15 + (40 - bar) * first / (ActionCount - MENU_ROWS);
        canvas_draw_line(canvas, 126, 15, 126, 54);
        canvas_draw_box(canvas, 125, top, 3, bar);
    } else if(screen.failed) {
        canvas_draw_str(canvas, 2, 28, "Bluetooth unavailable");
        canvas_draw_str(canvas, 2, 40, "Please restart app");
    } else if(!screen.connected) {
        canvas_draw_str(canvas, 2, 25, "Google TV > Settings >");
        canvas_draw_str(canvas, 2, 35, "Remotes & Accessories >");
        canvas_draw_str(canvas, 2, 45, "Pair; pick Control+name");
    } else {
        remote_button(canvas, 23, 16, InputKeyUp, screen.held & (1 << InputKeyUp));
        remote_button(canvas, 2, 29, InputKeyLeft, screen.held & (1 << InputKeyLeft));
        remote_button(canvas, 23, 29, InputKeyOk, screen.held & (1 << InputKeyOk));
        remote_button(canvas, 44, 29, InputKeyRight, screen.held & (1 << InputKeyRight));
        remote_button(canvas, 23, 42, InputKeyDown, screen.held & (1 << InputKeyDown));
        canvas_draw_str(canvas, 69, 24, "OK: Select");
        canvas_draw_str(canvas, 69, 34, "Back: Back");
        canvas_draw_str(canvas, 69, 45, "Hold Back:");
        canvas_draw_str(canvas, 69, 54, "Home, Vol...");
    }

    const char* footer = screen.toast      ? screen.toast :
                         screen.menu       ? "</>: Vol  Back: close" :
                         !screen.connected ? "Hold Back: projector menu" :
                                             "Hold OK: long press";
    canvas_draw_str_aligned(canvas, 64, 63, AlignCenter, AlignBottom, footer);
}

static void remote_input(InputEvent* event, void* context) {
    Remote* app = context;
    furi_message_queue_put(app->input, event, 0);
}

static void remote_bt_status(BtStatus status, void* context) {
    Remote* app = context;
    furi_mutex_acquire(app->lock, FuriWaitForever);
    app->screen.connected = status == BtStatusConnected;
    furi_mutex_release(app->lock);
    view_port_update(app->view_port);
}

static void remote_toast(Remote* app, const char* text, uint32_t ms) {
    furi_mutex_acquire(app->lock, FuriWaitForever);
    app->screen.toast = text;
    app->toast_until = furi_get_tick() + furi_ms_to_ticks(ms);
    furi_mutex_release(app->lock);
    view_port_update(app->view_port);
}

static bool remote_connected(Remote* app) {
    furi_mutex_acquire(app->lock, FuriWaitForever);
    bool connected = app->screen.connected;
    furi_mutex_release(app->lock);
    return connected && app->profile;
}

static void remote_report(Remote* app, InputKey key, bool down) {
    uint16_t code;
    switch(key) {
    case InputKeyUp:
        code = HID_KEYBOARD_UP_ARROW;
        break;
    case InputKeyDown:
        code = HID_KEYBOARD_DOWN_ARROW;
        break;
    case InputKeyLeft:
        code = HID_KEYBOARD_LEFT_ARROW;
        break;
    case InputKeyRight:
        code = HID_KEYBOARD_RIGHT_ARROW;
        break;
    case InputKeyOk:
        if(down) {
            ble_profile_hid_consumer_key_press(app->profile, HID_CONSUMER_MENU_PICK);
        } else {
            ble_profile_hid_consumer_key_release(app->profile, HID_CONSUMER_MENU_PICK);
        }
        return;
    default:
        return;
    }
    if(down) {
        ble_profile_hid_kb_press(app->profile, code);
    } else {
        ble_profile_hid_kb_release(app->profile, code);
    }
}

static void remote_set_held(Remote* app, InputKey key, bool down) {
    const uint8_t bit = 1 << key;
    if(down == ((app->screen.held & bit) != 0)) return;
    remote_report(app, key, down);
    furi_mutex_acquire(app->lock, FuriWaitForever);
    app->screen.held ^= bit;
    furi_mutex_release(app->lock);
    view_port_update(app->view_port);
}

static void remote_release_held(Remote* app) {
    for(uint8_t key = 0; key < InputKeyMAX; key++) {
        remote_set_held(app, (InputKey)key, false);
    }
}

static void remote_check_held(Remote* app) {
    if(!app->screen.held) return;
    if(!remote_connected(app)) {
        remote_release_held(app);
        return;
    }
    const uint32_t now = furi_get_tick();
    for(uint8_t key = 0; key < InputKeyMAX; key++) {
        if(now - app->held_seen[key] >= furi_ms_to_ticks(HOLD_LOST_MS)) {
            remote_set_held(app, (InputKey)key, false);
        }
    }
}

static bool remote_consumer(Remote* app, uint16_t code) {
    if(!remote_connected(app)) return false;
    remote_release_held(app);
    ble_profile_hid_consumer_key_press(app->profile, code);
    furi_delay_ms(code == HID_CONSUMER_POWER ? POWER_PULSE_MS : PULSE_MS);
    ble_profile_hid_consumer_key_release_all(app->profile);
    return true;
}

static void remote_projector_send(void) {
    const InfraredMessage message = {
        .protocol = InfraredProtocolNECext,
        .address = EPSON_IR_ADDRESS,
        .command = EPSON_IR_COMMAND,
        .repeat = false,
    };
    /* One frame plus a repeat, like a short press on the Epson remote. */
    infrared_send(&message, 2);
}

static void remote_projector_on(Remote* app) {
    remote_projector_send();
    remote_toast(app, "Projector power sent", 1500);
}

static void remote_projector_off(Remote* app) {
    remote_toast(app, "Projector off...", EPSON_CONFIRM_MS + 1000);
    remote_projector_send();
    furi_delay_ms(EPSON_CONFIRM_MS);
    remote_projector_send();
    remote_toast(app, "Projector off sent", 1500);
}

static void remote_run_action(Remote* app, Action action) {
    bool sent = true;
    switch(action) {
    case ActionHome:
        sent = remote_consumer(app, HID_CONSUMER_AC_HOME);
        break;
    case ActionVolumeUp:
        sent = remote_consumer(app, HID_CONSUMER_VOLUME_INCREMENT);
        break;
    case ActionVolumeDown:
        sent = remote_consumer(app, HID_CONSUMER_VOLUME_DECREMENT);
        break;
    case ActionMute:
        sent = remote_consumer(app, HID_CONSUMER_MUTE);
        break;
    case ActionPlayPause:
        sent = remote_consumer(app, HID_CONSUMER_PLAY_PAUSE);
        break;
    case ActionSearch:
        sent = remote_consumer(app, HID_CONSUMER_AC_SEARCH);
        break;
    case ActionTvPower:
        sent = remote_consumer(app, HID_CONSUMER_POWER);
        break;
    case ActionProjectorOn:
        remote_projector_on(app);
        break;
    case ActionProjectorOff:
        remote_projector_off(app);
        break;
    default:
        break;
    }
    if(!sent) remote_toast(app, "Google TV not connected", 1500);
}

/* Volume and mute keep the menu open so you can tap repeatedly. */
static bool action_keeps_menu(Action action) {
    return action == ActionVolumeUp || action == ActionVolumeDown || action == ActionMute ||
           action == ActionProjectorOn || action == ActionProjectorOff;
}

static void remote_set_menu(Remote* app, bool open) {
    remote_release_held(app);
    furi_mutex_acquire(app->lock, FuriWaitForever);
    app->screen.menu = open;
    if(open) app->screen.action = 0;
    furi_mutex_release(app->lock);
    view_port_update(app->view_port);
}

static bool remote_handle_menu(Remote* app, const InputEvent* event, uint8_t action) {
    const bool pressish = event->type == InputTypePress || event->type == InputTypeRepeat;
    if((event->key == InputKeyUp || event->key == InputKeyDown) && pressish) {
        furi_mutex_acquire(app->lock, FuriWaitForever);
        app->screen.action =
            (action + (event->key == InputKeyDown ? 1 : ActionCount - 1)) % ActionCount;
        furi_mutex_release(app->lock);
        view_port_update(app->view_port);
    } else if((event->key == InputKeyLeft || event->key == InputKeyRight) && pressish) {
        remote_run_action(app, event->key == InputKeyRight ? ActionVolumeUp : ActionVolumeDown);
    } else if(event->key == InputKeyBack && event->type == InputTypeShort) {
        remote_set_menu(app, false);
    } else if(event->key == InputKeyOk && event->type == InputTypeShort) {
        if(action == ActionExit) {
            return false;
        } else if(action == ActionClose) {
            remote_set_menu(app, false);
        } else {
            if(!action_keeps_menu((Action)action)) remote_set_menu(app, false);
            remote_run_action(app, (Action)action);
        }
    }
    return true;
}

static bool remote_handle_input(Remote* app, const InputEvent* event) {
    furi_mutex_acquire(app->lock, FuriWaitForever);
    const bool menu = app->screen.menu;
    const uint8_t action = app->screen.action;
    furi_mutex_release(app->lock);

    /* The menu opens even when disconnected: projector power is infrared. */
    if(event->key == InputKeyBack && event->type == InputTypeLong) {
        if(menu) return false;
        remote_set_menu(app, true);
        return true;
    }

    if(menu) return remote_handle_menu(app, event, action);

    if(event->key == InputKeyBack) {
        if(event->type == InputTypeShort) remote_consumer(app, HID_CONSUMER_AC_BACK);
        return true;
    }

    app->held_seen[event->key] = furi_get_tick();
    if(event->type == InputTypePress) {
        if(remote_connected(app)) remote_set_held(app, event->key, true);
    } else if(event->type == InputTypeRelease) {
        remote_set_held(app, event->key, false);
    }
    return true;
}

static void remote_expire(Remote* app) {
    const uint32_t now = furi_get_tick();
    bool changed = false;
    furi_mutex_acquire(app->lock, FuriWaitForever);
    if(app->screen.toast && (int32_t)(now - app->toast_until) >= 0) {
        app->screen.toast = NULL;
        changed = true;
    }
    furi_mutex_release(app->lock);
    if(changed) view_port_update(app->view_port);
}

static bool remote_beacon_setup(void) {
    GapExtraBeaconConfig config = {
        .min_adv_interval_ms = 100,
        .max_adv_interval_ms = 150,
        .adv_channel_map = GapAdvChannelMapAll,
        .adv_power_level = GapAdvPowerLevel_0dBm,
        .address_type = GapAddressTypePublic,
    };
    /* Same derivation as ble_profile_hid_get_config() with no params. */
    memcpy(config.address, furi_hal_version_get_ble_mac(), sizeof(config.address));
    config.address[2]++;

    uint8_t data[EXTRA_BEACON_MAX_DATA_SIZE];
    uint8_t len = 0;
    data[len++] = 2; /* Flags: LE general discoverable, BR/EDR not supported */
    data[len++] = 0x01;
    data[len++] = 0x06;
    data[len++] = 3; /* Appearance */
    data[len++] = 0x19;
    data[len++] = GAP_APPEARANCE_HID_KEYBOARD & 0xFF;
    data[len++] = GAP_APPEARANCE_HID_KEYBOARD >> 8;
    data[len++] = 3; /* Complete list of 16-bit service UUIDs: HID */
    data[len++] = 0x03;
    data[len++] = HID_SERVICE_UUID & 0xFF;
    data[len++] = HID_SERVICE_UUID >> 8;

    /* Complete local name, matching the HID profile's "Control <name>". */
    char name[EXTRA_BEACON_MAX_DATA_SIZE];
    if(remote_name[0]) {
        strlcpy(name, remote_name, sizeof(name));
    } else {
        snprintf(name, sizeof(name), "Control %s", furi_hal_version_get_name_ptr());
    }
    size_t name_len = strlen(name);
    const size_t room = sizeof(data) - len - 2;
    if(name_len > room) name_len = room;
    data[len++] = name_len + 1;
    data[len++] = name_len == strlen(name) ? 0x09 : 0x08;
    memcpy(&data[len], name, name_len);
    len += name_len;

    if(!furi_hal_bt_extra_beacon_set_config(&config)) {
        FURI_LOG_E(TAG, "beacon config failed");
        return false;
    }
    if(!furi_hal_bt_extra_beacon_set_data(data, len)) {
        FURI_LOG_E(TAG, "beacon data failed");
        return false;
    }
    return true;
}

/* Run the beacon only while waiting for Google TV to connect. */
static void remote_beacon_update(Remote* app) {
    if(!app->beacon_ok) return;
    furi_mutex_acquire(app->lock, FuriWaitForever);
    const bool want = !app->screen.connected;
    furi_mutex_release(app->lock);
    if(want == app->beacon_on) return;
    const bool ok = want ? furi_hal_bt_extra_beacon_start() : furi_hal_bt_extra_beacon_stop();
    if(ok) {
        app->beacon_on = want;
    } else {
        FURI_LOG_E(TAG, "beacon %s failed", want ? "start" : "stop");
        app->beacon_ok = false;
    }
}

int32_t google_tv_remote_app(void* context) {
    UNUSED(context);
    Remote* app = malloc(sizeof(Remote));
    memset(app, 0, sizeof(Remote));
    app->input = furi_message_queue_alloc(32, sizeof(InputEvent));
    app->lock = furi_mutex_alloc(FuriMutexTypeNormal);
    app->view_port = view_port_alloc();
    view_port_draw_callback_set(app->view_port, remote_draw, app);
    view_port_input_callback_set(app->view_port, remote_input, app);
    app->gui = furi_record_open(RECORD_GUI);
    app->bt = furi_record_open(RECORD_BT);
    gui_add_view_port(app->gui, app->view_port, GuiLayerFullscreen);

    bt_disconnect(app->bt);
    furi_delay_ms(200);
    Storage* storage = furi_record_open(RECORD_STORAGE);
    storage_common_mkdir(storage, REMOTE_BOND_DIR);
    remote_name_load(storage);
    furi_record_close(RECORD_STORAGE);
    bt_keys_storage_set_storage_path(app->bt, REMOTE_BOND_PATH);
    app->profile = bt_profile_start(app->bt, &remote_profile, NULL);
    if(app->profile) {
        bt_set_status_changed_callback(app->bt, remote_bt_status, app);
        furi_hal_bt_start_advertising();
        app->beacon_ok = remote_beacon_setup();
    } else {
        furi_mutex_acquire(app->lock, FuriWaitForever);
        app->screen.failed = true;
        furi_mutex_release(app->lock);
        view_port_update(app->view_port);
    }

    InputEvent event;
    bool running = true;
    while(running) {
        if(furi_message_queue_get(app->input, &event, furi_ms_to_ticks(50)) == FuriStatusOk) {
            running = remote_handle_input(app, &event);
        }
        if(!furi_message_queue_get_count(app->input)) remote_check_held(app);
        remote_expire(app);
        remote_beacon_update(app);
    }

    if(app->beacon_on) furi_hal_bt_extra_beacon_stop();

    bt_set_status_changed_callback(app->bt, NULL, NULL);
    if(app->profile) {
        ble_profile_hid_kb_release_all(app->profile);
        ble_profile_hid_consumer_key_release_all(app->profile);
    }
    bt_disconnect(app->bt);
    furi_delay_ms(200);
    bt_keys_storage_set_default_path(app->bt);
    if(!bt_profile_restore_default(app->bt)) {
        FURI_LOG_E(TAG, "Could not restore default Bluetooth profile");
    }

    view_port_enabled_set(app->view_port, false);
    gui_remove_view_port(app->gui, app->view_port);
    view_port_free(app->view_port);
    furi_record_close(RECORD_BT);
    furi_record_close(RECORD_GUI);
    furi_message_queue_free(app->input);
    furi_mutex_free(app->lock);
    free(app);
    return 0;
}

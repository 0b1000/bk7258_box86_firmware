#include "box86_input.h"

#include <stddef.h>
#include <stdio.h>
#include <os/os.h>

#include "../box86_display.h"
#include "box86_touch.h"
#include "rg_input.h"

#define VERTICAL_KEYS (RG_KEY_UP | RG_KEY_DOWN)
#define HORIZONTAL_KEYS (RG_KEY_LEFT | RG_KEY_RIGHT)
#define DIRECTION_KEYS (VERTICAL_KEYS | HORIZONTAL_KEYS)

typedef struct {
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
    uint32_t key;
} virtual_key_t;

enum {
    PAD_X = 12,
    PAD_Y = 350,
    PAD_EDGE = 40,
    PAD_STEP = 42,
    SYSTEM_KEY_WIDTH = 80,
    SYSTEM_KEY_GAP = 4,
    SYSTEM_KEY_Y = 431,
    SYSTEM_KEY_HEIGHT = 43,
    MENU_KEY_WIDTH = 96,
    MENU_KEY_Y = 350,
    MENU_KEY_HEIGHT = 39,
    SYSTEM_CAP_HEIGHT = 28,
    ACTION_AB_RADIUS = 26,
    CONTROL_PAD_SIZE = BOX86_INPUT_HEIGHT - BOX86_INPUT_OVERLAY_Y,
    DPAD_CENTER_X = CONTROL_PAD_SIZE / 2,
    ACTION_PAD_X = BOX86_INPUT_WIDTH - CONTROL_PAD_SIZE,
    ACTION_CENTER_X = ACTION_PAD_X + CONTROL_PAD_SIZE / 2,
    CONTROL_PAD_CENTER_Y = BOX86_INPUT_OVERLAY_Y + CONTROL_PAD_SIZE / 2,
    ACTION_DIAMOND_OFFSET = 36,
    STICK_CENTER_X = PAD_X + PAD_STEP + PAD_EDGE / 2,
    STICK_CENTER_Y = PAD_Y + PAD_STEP + PAD_EDGE / 2,
    STICK_BASE_RADIUS = 58,
    STICK_DEAD_ZONE = 10,
    STICK_TRAVEL = 27,
    NO_TOUCH_CONTACT = BOX86_TOUCH_TRACK_IDS,
};

static const virtual_key_t direction_keys[] = {
    { PAD_X + PAD_STEP, PAD_Y, PAD_EDGE, PAD_EDGE, RG_KEY_UP },
    { PAD_X, PAD_Y + PAD_STEP, PAD_EDGE, PAD_EDGE, RG_KEY_LEFT },
    { PAD_X + 2 * PAD_STEP, PAD_Y + PAD_STEP, PAD_EDGE, PAD_EDGE, RG_KEY_RIGHT },
    { PAD_X + PAD_STEP, PAD_Y + 2 * PAD_STEP, PAD_EDGE, PAD_EDGE, RG_KEY_DOWN },
};
static const virtual_key_t direction_pad = {
    0, BOX86_INPUT_OVERLAY_Y, CONTROL_PAD_SIZE, CONTROL_PAD_SIZE, 0,
};
static const virtual_key_t system_keys[] = {
    { (BOX86_INPUT_WIDTH - SYSTEM_KEY_GAP) / 2 - SYSTEM_KEY_WIDTH,
      SYSTEM_KEY_Y, SYSTEM_KEY_WIDTH, SYSTEM_KEY_HEIGHT, RG_KEY_SELECT },
    { (BOX86_INPUT_WIDTH + SYSTEM_KEY_GAP) / 2,
      SYSTEM_KEY_Y, SYSTEM_KEY_WIDTH, SYSTEM_KEY_HEIGHT, RG_KEY_START },
    { (BOX86_INPUT_WIDTH - MENU_KEY_WIDTH) / 2,
      MENU_KEY_Y, MENU_KEY_WIDTH, MENU_KEY_HEIGHT, RG_KEY_MENU },
};
static const virtual_key_t action_pad = {
    ACTION_PAD_X, BOX86_INPUT_OVERLAY_Y, CONTROL_PAD_SIZE, CONTROL_PAD_SIZE, 0,
};
static const virtual_key_t show_key = { 431, 443, 45, 34, 0 };

typedef struct {
    int x;
    int y;
    uint32_t key;
} action_key_t;

static const action_key_t action_keys_ab[] = {
    { ACTION_CENTER_X - 22,
      SYSTEM_KEY_Y + SYSTEM_KEY_HEIGHT / 2 + SYSTEM_CAP_HEIGHT / 2 - ACTION_AB_RADIUS, RG_KEY_A },
    { ACTION_CENTER_X + 34,
      MENU_KEY_Y + MENU_KEY_HEIGHT / 2 - SYSTEM_CAP_HEIGHT / 2 + ACTION_AB_RADIUS, RG_KEY_B },
};

static const action_key_t action_keys_abxy[] = {
    { ACTION_CENTER_X, CONTROL_PAD_CENTER_Y + ACTION_DIAMOND_OFFSET, RG_KEY_A },
    { ACTION_CENTER_X + ACTION_DIAMOND_OFFSET, CONTROL_PAD_CENTER_Y, RG_KEY_B },
    { ACTION_CENTER_X - ACTION_DIAMOND_OFFSET, CONTROL_PAD_CENTER_Y, RG_KEY_X },
    { ACTION_CENTER_X, CONTROL_PAD_CENTER_Y - ACTION_DIAMOND_OFFSET, RG_KEY_Y },
};

typedef struct {
    uint32_t held;
    uint32_t pressed;
} input_state_t;

static beken_mutex_t input_lock;
static input_state_t touch;
static input_state_t usb_gp;
static bool gp_connected;
static bool gp_force_touch;
static bool auto_hide_touch = true;

static inline bool gp_fullscreen_unlocked(void)
{
    return auto_hide_touch && gp_connected && !gp_force_touch;
}

#define GP_STICK_DEADZONE 12000

static uint32_t map_gp_buttons(uint32_t btns)
{
    uint32_t keys = 0;
    if (btns & (1u << GP_BTN_UP))    keys |= RG_KEY_UP;
    if (btns & (1u << GP_BTN_DOWN))  keys |= RG_KEY_DOWN;
    if (btns & (1u << GP_BTN_LEFT))  keys |= RG_KEY_LEFT;
    if (btns & (1u << GP_BTN_RIGHT)) keys |= RG_KEY_RIGHT;
    if (btns & (1u << GP_BTN_A))     keys |= RG_KEY_A;
    if (btns & (1u << GP_BTN_B))     keys |= RG_KEY_B;
    if (btns & (1u << GP_BTN_X))     keys |= RG_KEY_X;
    if (btns & (1u << GP_BTN_Y))     keys |= RG_KEY_Y;
    if (btns & (1u << GP_BTN_LB))    keys |= RG_KEY_L;
    if (btns & (1u << GP_BTN_RB))    keys |= RG_KEY_R;
    if (btns & (1u << GP_BTN_VIEW))  keys |= RG_KEY_SELECT;
    if (btns & (1u << GP_BTN_MENU))  keys |= RG_KEY_START;
    if (btns & (1u << GP_BTN_HOME))  keys |= RG_KEY_MENU;
    if (btns & ((1u << GP_BTN_L3) | (1u << GP_BTN_R3))) keys |= RG_KEY_OPTION;
    return keys;
}

static uint32_t map_gp_state(const gamepad_state_t *state, uint32_t *edge_out)
{
    if (!state || !state->connected || state->proto == GP_PROTO_NONE) {
        if (edge_out) {
            *edge_out = 0;
        }
        return 0;
    }

    uint32_t keys = map_gp_buttons(state->buttons_pressed);
    if (state->lx <= -GP_STICK_DEADZONE) keys |= RG_KEY_LEFT;
    if (state->lx >= GP_STICK_DEADZONE)  keys |= RG_KEY_RIGHT;
    if (state->ly <= -GP_STICK_DEADZONE) keys |= RG_KEY_UP;
    if (state->ly >= GP_STICK_DEADZONE)  keys |= RG_KEY_DOWN;

    if ((keys & VERTICAL_KEYS) == VERTICAL_KEYS) {
        keys &= ~VERTICAL_KEYS;
    }
    if ((keys & HORIZONTAL_KEYS) == HORIZONTAL_KEYS) {
        keys &= ~HORIZONTAL_KEYS;
    }

    if (edge_out) {
        uint32_t edges = map_gp_buttons(state->buttons_edge);
        *edge_out = edges;
    }
    return keys;
}

bool box86_input_submit_gamepad(const gamepad_state_t *state)
{
    if (!input_lock) {
        return false;
    }

    bool connected = state && state->connected && state->proto != GP_PROTO_NONE;
    uint32_t edges = 0;
    uint32_t held = map_gp_state(state, &edges);

    rtos_lock_mutex(&input_lock);
    bool old_fs = gp_fullscreen_unlocked();
    gp_connected = connected;
    if (!connected) {
        gp_force_touch = false;
    } else if (state->buttons_pressed != 0 || edges != 0) {
        /* Any gamepad button press returns from temporary touch mode to fullscreen. */
        gp_force_touch = false;
    }
    bool new_fs = gp_fullscreen_unlocked();

    usb_gp.pressed |= (held & ~usb_gp.held) | edges;
    usb_gp.held = held;
    if (!connected) {
        usb_gp.pressed = 0;
    }
    rtos_unlock_mutex(&input_lock);

    if (old_fs != new_fs) {
        box86_display_set_fullscreen(new_fs);
        if (!new_fs) {
            box86_display_invalidate_overlay();
        }
    }
    return true;
}
static uint16_t direction_capture;
static uint8_t last_direction[BOX86_TOUCH_TRACK_IDS];
static uint8_t dpad_contact = NO_TOUCH_CONTACT;
static box86_touch_direction_t touch_direction = BOX86_TOUCH_DPAD;
static box86_touch_actions_t touch_actions = BOX86_TOUCH_AB;
static uint8_t stick_contact = NO_TOUCH_CONTACT;
static int8_t stick_x;
static int8_t stick_y;
static bool playing;
static bool overlay = true;
static bool perf_enabled;
static int perf_fps;
static int perf_busy;
static bool touch_down;
static bool wait_for_release;

static bool contains(const virtual_key_t *key, const box86_touch_point_t *point)
{
    return point->x >= key->x && point->x < key->x + key->width &&
           point->y >= key->y && point->y < key->y + key->height;
}

static int magnitude(int value)
{
    return value < 0 ? -value : value;
}

static uint32_t direction_at(int dx, int dy)
{
    int ax = magnitude(dx);
    int ay = magnitude(dy);
    uint32_t result = 0;

    /* tan(22.5°) ≈ 106/256. Diagonal sectors press both axes. */
    if (ax * 256 > ay * 106) {
        result |= dx < 0 ? RG_KEY_LEFT : RG_KEY_RIGHT;
    }
    if (ay * 256 > ax * 106) {
        result |= dy < 0 ? RG_KEY_UP : RG_KEY_DOWN;
    }
    return result;
}

static uint32_t action_at(int x, int y, box86_touch_actions_t actions)
{
    int dx = x - ACTION_CENTER_X;
    int dy = y - CONTROL_PAD_CENTER_Y;
    if (actions == BOX86_TOUCH_AB) {
        return dy >= dx ? RG_KEY_A : RG_KEY_B;
    }
    if (magnitude(dy) >= magnitude(dx)) {
        return dy >= 0 ? RG_KEY_A : RG_KEY_Y;
    }
    return dx >= 0 ? RG_KEY_B : RG_KEY_X;
}

static uint32_t stick_at(const box86_touch_point_t *point)
{
    int dx = point->x - STICK_CENTER_X;
    int dy = point->y - STICK_CENTER_Y;
    int ax = magnitude(dx);
    int ay = magnitude(dy);
    if (stick_contact == NO_TOUCH_CONTACT) {
        if (ax > STICK_BASE_RADIUS || ay > STICK_BASE_RADIUS ||
            dx * dx + dy * dy > STICK_BASE_RADIUS * STICK_BASE_RADIUS) {
            return 0;
        }
        stick_contact = point->id;
    }
    if (stick_contact != point->id) {
        return 0;
    }
    if (ax <= STICK_DEAD_ZONE && ay <= STICK_DEAD_ZONE &&
        dx * dx + dy * dy <= STICK_DEAD_ZONE * STICK_DEAD_ZONE) {
        stick_x = 0;
        stick_y = 0;
        return 0;
    }

    int major = ax > ay ? ax : ay;
    int minor = ax > ay ? ay : ax;
    int radius = major + (minor * 7 + 8) / 16;
    stick_x = radius <= STICK_TRAVEL ? dx : dx * STICK_TRAVEL / radius;
    stick_y = radius <= STICK_TRAVEL ? dy : dy * STICK_TRAVEL / radius;

    return direction_at(dx, dy);
}

static uint32_t hit_key(const virtual_key_t *keys, size_t count, const box86_touch_point_t *point)
{
    for (size_t i = 0; i < count; ++i) {
        if (contains(&keys[i], point)) {
            return keys[i].key;
        }
    }
    return 0;
}

static uint32_t touch_key(const box86_touch_point_t *point, uint16_t id_bit)
{
    if (touch_direction == BOX86_TOUCH_JOYSTICK) {
        uint32_t direction = stick_at(point);
        if (stick_contact == point->id) {
            return direction;
        }
    } else {
        if (contains(&direction_pad, point)) {
            int dx = point->x - DPAD_CENTER_X;
            int dy = point->y - CONTROL_PAD_CENTER_Y;
            last_direction[point->id] = direction_at(dx, dy);
            direction_capture |= id_bit;
        }
        if (direction_capture & id_bit) {
            return last_direction[point->id];
        }
    }
    if (contains(&action_pad, point)) {
        return action_at(point->x, point->y, touch_actions);
    }
    return hit_key(system_keys, sizeof(system_keys) / sizeof(system_keys[0]), point);
}

static void cancel_touch(void)
{
    touch = (input_state_t){0};
    direction_capture = 0;
    dpad_contact = NO_TOUCH_CONTACT;
    stick_contact = NO_TOUCH_CONTACT;
    stick_x = 0;
    stick_y = 0;
    wait_for_release = touch_down;
}

void box86_input_set_touch_layout(box86_touch_direction_t direction, box86_touch_actions_t actions)
{
    if (direction != BOX86_TOUCH_JOYSTICK) {
        direction = BOX86_TOUCH_DPAD;
    }
    if (actions != BOX86_TOUCH_ABXY) {
        actions = BOX86_TOUCH_AB;
    }

    if (input_lock) {
        rtos_lock_mutex(&input_lock);
    }
    bool changed = touch_direction != direction || touch_actions != actions;
    if (changed) {
        touch_direction = direction;
        touch_actions = actions;
        cancel_touch();
    }
    if (input_lock) {
        rtos_unlock_mutex(&input_lock);
        if (changed) {
            box86_display_invalidate_overlay();
        }
    }
}

void box86_input_set_auto_hide(bool enabled)
{
    bool old_fs = false;
    bool new_fs = false;

    if (input_lock) {
        rtos_lock_mutex(&input_lock);
        old_fs = gp_fullscreen_unlocked();
        auto_hide_touch = enabled;
        if (enabled) {
            gp_force_touch = false;
        }
        new_fs = gp_fullscreen_unlocked();
        rtos_unlock_mutex(&input_lock);
    } else {
        auto_hide_touch = enabled;
        if (enabled) {
            gp_force_touch = false;
        }
        return;
    }

    if (old_fs != new_fs) {
        box86_display_set_fullscreen(new_fs);
        if (!new_fs) {
            box86_display_invalidate_overlay();
        }
    }
}

void box86_input_set_perf_enabled(bool enabled)
{
    if (input_lock) {
        rtos_lock_mutex(&input_lock);
    }
    bool changed = perf_enabled != enabled;
    perf_enabled = enabled;
    if (input_lock) {
        bool need_redraw = changed && overlay;
        rtos_unlock_mutex(&input_lock);
        if (need_redraw) {
            box86_display_invalidate_overlay();
        }
    }
}

void box86_input_update_perf_stats(int render_fps, int total_fps, int busy_pct)
{
    (void)total_fps;
    if (!input_lock) {
        return;
    }
    if (render_fps < 0) {
        render_fps = 0;
    } else if (render_fps > 999) {
        render_fps = 999;
    }
    if (busy_pct < 0) {
        busy_pct = 0;
    } else if (busy_pct > 100) {
        busy_pct = 100;
    }

    rtos_lock_mutex(&input_lock);
    bool should_refresh = perf_enabled && overlay &&
                          (perf_fps != render_fps || perf_busy != busy_pct);
    perf_fps = render_fps;
    perf_busy = busy_pct;
    rtos_unlock_mutex(&input_lock);

    if (should_refresh) {
        box86_display_invalidate_overlay();
    }
}

static void submit_touch(const box86_touch_point_t *points, size_t count)
{
    rtos_lock_mutex(&input_lock);
    uint32_t previous = touch.held;
    bool old_overlay = overlay;
    bool old_fs = gp_fullscreen_unlocked();
    bool new_fs = old_fs;
    int8_t previous_stick_x = stick_x;
    int8_t previous_stick_y = stick_y;
    if (!points) {
        /* A failed read cannot establish that a held finger has lifted. */
        cancel_touch();
    } else {
        touch_down = count != 0;
        if (!touch_down) {
            wait_for_release = false;
        } else if (old_fs) {
            /* Tap while gamepad fullscreen is active temporarily brings back touch controls. */
            gp_force_touch = true;
            new_fs = false;
            wait_for_release = true;
        }
        if (stick_contact != NO_TOUCH_CONTACT) {
            size_t i = 0;
            while (i < count && points[i].id != stick_contact) {
                ++i;
            }
            if (i == count) {
                stick_contact = NO_TOUCH_CONTACT;
                stick_x = 0;
                stick_y = 0;
            }
        }
    }

    uint16_t present = 0;
    uint32_t held = 0;
    uint8_t first_direction = NO_TOUCH_CONTACT;
    for (size_t i = 0; points && !wait_for_release && i < count; ++i) {
        const box86_touch_point_t *point = &points[i];
        if (point->id >= BOX86_TOUCH_TRACK_IDS) {
            continue;
        }
        uint16_t id_bit = (uint16_t)(1U << point->id);
        if (present & id_bit) {
            continue;
        }
        present |= id_bit;

        if (!overlay && contains(&show_key, &points[i])) {
            overlay = true;
            wait_for_release = true;
            held = 0;
            break;
        }
        if (overlay) {
            uint32_t key = touch_key(point, id_bit);
            if (direction_capture & id_bit) {
                if (first_direction == NO_TOUCH_CONTACT) {
                    first_direction = point->id;
                }
            } else {
                held |= key;
            }
        }
    }
    direction_capture &= present;
    /* Keep the captured finger even if the controller reorders the contacts. */
    if (dpad_contact == NO_TOUCH_CONTACT || !(direction_capture & (1U << dpad_contact))) {
        dpad_contact = first_direction;
    }
    if (dpad_contact != NO_TOUCH_CONTACT) {
        uint32_t direction = last_direction[dpad_contact];
        if (direction != (previous & DIRECTION_KEYS)) {
            touch.pressed &= ~DIRECTION_KEYS;
        }
        held |= direction;
    }
    touch.pressed |= held & ~touch.held;
    touch.held = held;
    bool changed = held != previous || old_overlay != overlay ||
                   stick_x != previous_stick_x || stick_y != previous_stick_y;
    rtos_unlock_mutex(&input_lock);
    if (old_fs != new_fs) {
        box86_display_set_fullscreen(new_fs);
        box86_display_invalidate_overlay();
    } else if (changed) {
        box86_display_invalidate_overlay();
    }
}

int box86_input_init(void)
{
    if (input_lock) {
        return 0;
    }

    int status = rtos_init_mutex(&input_lock);
    if (status != 0) {
        return status;
    }

    return box86_touch_open(BOX86_INPUT_WIDTH, BOX86_INPUT_HEIGHT, submit_touch);
}

uint32_t box86_input_read(void)
{
    if (!input_lock) {
        return 0;
    }

    rtos_lock_mutex(&input_lock);
    /* Menus need a one-shot action. Other buttons remain down while held. */
    uint32_t held = (touch.held | usb_gp.held) & ~(RG_KEY_MENU | RG_KEY_OPTION);
    uint32_t pressed = touch.pressed | usb_gp.pressed;
    touch.pressed = 0;
    usb_gp.pressed = 0;
    rtos_unlock_mutex(&input_lock);

    if (held & VERTICAL_KEYS) {
        pressed &= ~VERTICAL_KEYS;
    }
    if (held & HORIZONTAL_KEYS) {
        pressed &= ~HORIZONTAL_KEYS;
    }
    uint32_t result = held | pressed;
    if ((result & VERTICAL_KEYS) == VERTICAL_KEYS) {
        result &= ~VERTICAL_KEYS;
    }
    if ((result & HORIZONTAL_KEYS) == HORIZONTAL_KEYS) {
        result &= ~HORIZONTAL_KEYS;
    }
    return result;
}

void box86_input_set_game_mode(bool game)
{
    if (!input_lock) {
        return;
    }

    rtos_lock_mutex(&input_lock);
    bool changed = playing != game;
    if (changed) {
        playing = game;
        cancel_touch();
        if (!playing) {
            overlay = true;
        }
    }
    rtos_unlock_mutex(&input_lock);
    if (changed) {
        box86_display_invalidate_overlay();
    }
}

void box86_input_set_overlay_visible(bool visible)
{
    if (!input_lock) {
        return;
    }

    rtos_lock_mutex(&input_lock);
    bool changed = overlay != visible;
    if (changed) {
        overlay = visible;
        cancel_touch();
    }
    rtos_unlock_mutex(&input_lock);
    if (changed) {
        box86_display_invalidate_overlay();
    }
}

bool box86_input_overlay_visible(void)
{
    if (!input_lock) {
        return true;
    }

    rtos_lock_mutex(&input_lock);
    bool visible = gp_fullscreen_unlocked() ? false : overlay;
    rtos_unlock_mutex(&input_lock);
    return visible;
}

bool box86_input_fullscreen_active(void)
{
    if (!input_lock) {
        return false;
    }

    rtos_lock_mutex(&input_lock);
    bool active = gp_fullscreen_unlocked();
    rtos_unlock_mutex(&input_lock);
    return active;
}

#define RGB565(rgb) ((uint16_t)((((rgb) >> 8) & 0xf800u) | \
                                (((rgb) >> 5) & 0x07e0u) | (((rgb) >> 3) & 0x001fu)))
#define PANEL RGB565(0x202832)
#define SHADOW RGB565(0x10151b)
#define INK RGB565(0xeee9da)
#define ACTIVE_INK RGB565(0x232629)

typedef struct {
    uint8_t width;
    uint8_t height;
    const uint8_t *pixels;
} mask_t;

typedef struct {
    uint8_t solid_x;
    uint32_t coverage;
} corner_row_t;

#include "box86_input_masks.h"

static void fill_span(uint16_t *pixels, unsigned width, uint16_t color)
{
    for (unsigned x = 0; x < width; ++x) {
        pixels[x] = color;
    }
}

static void fill(uint16_t *buffer, unsigned stride, unsigned x, unsigned y,
                 unsigned width, unsigned height, uint16_t color)
{
    uint16_t *row = buffer + y * stride + x;
    for (unsigned i = 0; i < height; ++i, row += stride) {
        fill_span(row, width, color);
    }
}

static uint16_t blend(uint16_t background, uint16_t color, unsigned coverage)
{
    unsigned inverse = 16 - coverage;
    unsigned red = ((background >> 11) * inverse + (color >> 11) * coverage + 8) >> 4;
    unsigned green = (((background >> 5) & 63) * inverse + ((color >> 5) & 63) * coverage + 8) >> 4;
    unsigned blue = ((background & 31) * inverse + (color & 31) * coverage + 8) >> 4;
    return (uint16_t)((red << 11) | (green << 5) | blue);
}

static void rounded_row(uint16_t *row, unsigned width, const corner_row_t *corner,
                        uint16_t color)
{
    unsigned inset = corner->solid_x;
    fill_span(row + inset, width - 2 * inset, color);

    uint32_t coverage = corner->coverage;
    while (coverage != 0) {
        --inset;
        unsigned alpha = coverage & 15;
        if (alpha != 0) {
            unsigned right = width - 1 - inset;
            row[inset] = blend(row[inset], color, alpha);
            row[right] = blend(row[right], color, alpha);
        }
        coverage >>= 4;
    }
}

/* Fill the center at full coverage and blend just the curved edge. */
static void rounded(uint16_t *buffer, unsigned stride, unsigned x, unsigned y,
                    unsigned width, unsigned height, const corner_row_t *corners,
                    unsigned radius, uint16_t color)
{
    uint16_t *top = buffer + y * stride + x;
    uint16_t *bottom = top + (height - 1) * stride;
    for (unsigned i = 0; i < radius; ++i, top += stride, bottom -= stride) {
        rounded_row(top, width, &corners[i], color);
        rounded_row(bottom, width, &corners[i], color);
    }
    if (height > 2 * radius) {
        fill(buffer, stride, x, y + radius, width, height - 2 * radius, color);
    }
}

enum {
    MASK_FLIP_X = 1U << 0,
    MASK_FLIP_Y = 1U << 1,
    MASK_TRANSPOSE = 1U << 2,
};

static void draw_mask(uint16_t *buffer, unsigned stride, unsigned cx, unsigned cy,
                      const mask_t *mask, uint16_t background, uint16_t ink, unsigned transform)
{
    bool transpose = (transform & MASK_TRANSPOSE) != 0;
    unsigned width = transpose ? mask->height : mask->width;
    unsigned height = transpose ? mask->width : mask->height;
    uint16_t *row = buffer + (cy - height / 2) * stride + cx - width / 2;
    const uint8_t *coverage = mask->pixels;
    int dx = transpose ? (int)stride : 1;
    int dy = transpose ? 1 : (int)stride;

    if (transform & MASK_FLIP_X) {
        row += width - 1;
        if (transpose) {
            dy = -dy;
        } else {
            dx = -dx;
        }
    }
    if (transform & MASK_FLIP_Y) {
        row += (height - 1) * stride;
        if (transpose) {
            dx = -dx;
        } else {
            dy = -dy;
        }
    }

    /* Each icon sits on a uniform face, so all blends share one small palette. */
    uint16_t shades[17];
    for (unsigned i = 1; i < 16; ++i) {
        shades[i] = blend(background, ink, i);
    }
    shades[16] = ink;
    for (unsigned y = 0; y < mask->height; ++y, row += dy) {
        for (unsigned x = 0; x < mask->width; ++x) {
            unsigned alpha = *coverage++;
            if (alpha != 0) {
                row[(int)x * dx] = shades[alpha];
            }
        }
    }
}

static void draw_direction(uint16_t *buffer, unsigned stride, unsigned y_origin,
                           const virtual_key_t *key, bool down)
{
    unsigned ky = key->y - y_origin;
    unsigned cx = key->x + key->width / 2;
    unsigned cy = ky + key->height / 2;
    rounded(buffer, stride, key->x + 1, ky + 2, key->width - 2, key->height - 3,
            corner_8, 8, SHADOW);
    unsigned y = ky + (down ? 4 : 1);
    rounded(buffer, stride, key->x + 1, y, key->width - 2, key->height - 5,
            corner_8, 8, down ? RGB565(0xecc18a) : RGB565(0x65717a));
    uint16_t face = down ? RGB565(0xdbab74) : RGB565(0x485461);
    rounded(buffer, stride, key->x + 3, y + 2, key->width - 6, key->height - 9,
            corner_6, 6, face);
    unsigned transform = 0;
    if (key->key & HORIZONTAL_KEYS) {
        transform = MASK_TRANSPOSE | (key->key == RG_KEY_RIGHT ? MASK_FLIP_X : 0);
    } else if (key->key == RG_KEY_DOWN) {
        transform = MASK_FLIP_Y;
    }
    draw_mask(buffer, stride, cx, cy - (down ? 0 : 2), &direction_arrow, face,
              down ? ACTIVE_INK : INK, transform);
}

static void draw_circle(uint16_t *buffer, unsigned stride, int x, int y,
                        const corner_row_t *corners, unsigned radius, uint16_t color)
{
    rounded(buffer, stride, x - (int)radius, y - (int)radius,
            radius * 2, radius * 2, corners, radius, color);
}

static void draw_stick(uint16_t *buffer, unsigned stride, unsigned y_origin, int dx, int dy)
{
    int base_y = STICK_CENTER_Y - (int)y_origin;
    draw_circle(buffer, stride, STICK_CENTER_X, base_y, corner_58, STICK_BASE_RADIUS,
                RGB565(0x53616c));
    draw_circle(buffer, stride, STICK_CENTER_X, base_y, corner_52, 52, RGB565(0x151e28));
    int x = STICK_CENTER_X + dx;
    int y = base_y + dy;
    bool moved = dx || dy;
    draw_circle(buffer, stride, x, y + 3, corner_29, 29, SHADOW);
    draw_circle(buffer, stride, x, y, corner_29, 29,
                moved ? RGB565(0xecc18a) : RGB565(0x7c8992));
    draw_circle(buffer, stride, x, y, corner_26, 26,
                moved ? RGB565(0xdbab74) : RGB565(0x4b5965));
    draw_circle(buffer, stride, x, y, corner_22, 22,
                moved ? RGB565(0xe0b682) : RGB565(0x53616e));
}

static void draw_action(uint16_t *buffer, unsigned stride, unsigned y_origin,
                        const action_key_t *button, uint32_t held, bool compact)
{
    uint16_t edge;
    uint16_t face;
    uint16_t active;
    const mask_t *label;
    switch (button->key) {
    case RG_KEY_A:
        edge = RGB565(0x82ab84);
        face = RGB565(0x466a56);
        active = RGB565(0xa5ce99);
        label = &a_label;
        break;
    case RG_KEY_B:
        edge = RGB565(0xbd7776);
        face = RGB565(0x8c4853);
        active = RGB565(0xe8a194);
        label = &b_label;
        break;
    case RG_KEY_X:
        edge = RGB565(0x839fc0);
        face = RGB565(0x445f85);
        active = RGB565(0x9bbce4);
        label = &x_label;
        break;
    default:
        edge = RGB565(0xbfa178);
        face = RGB565(0x7c6344);
        active = RGB565(0xe6c28a);
        label = &y_label;
        break;
    }

    bool down = (button->key & held) != 0;
    unsigned radius = compact ? 21 : ACTION_AB_RADIUS;
    unsigned face_radius = compact ? 17 : 22;
    unsigned shadow_offset = compact ? (down ? 1 : 3) : (down ? 0 : 1);
    int by = button->y - (int)y_origin;
    int face_y = by + (compact ? 1 : 0);
    const corner_row_t *outline = compact ? corner_21 : corner_26;
    const corner_row_t *inside = compact ? corner_17 : corner_22;
    draw_circle(buffer, stride, button->x, by + (int)shadow_offset, outline, radius, SHADOW);
    draw_circle(buffer, stride, button->x, by, outline, radius, down ? INK : edge);
    draw_circle(buffer, stride, button->x, face_y, inside, face_radius, down ? active : face);
    draw_mask(buffer, stride, button->x, face_y, label, down ? active : face,
              down ? ACTIVE_INK : INK, 0);
}

static void draw_system_key(uint16_t *buffer, unsigned stride, unsigned y_origin,
                            const virtual_key_t *key, bool down)
{
    unsigned cx = key->x + key->width / 2;
    unsigned cy = (key->y - y_origin) + key->height / 2;
    unsigned x = key->x + 3;
    unsigned y = cy - SYSTEM_CAP_HEIGHT / 2 + (down ? 2 : 0);
    unsigned width = key->width - 6;
    bool menu = key->key == RG_KEY_MENU;
    uint16_t edge = menu ? RGB565(0xb79871) : RGB565(0x5f6a74);
    uint16_t face = down ? RGB565(0xe7b783) : RGB565(0x35414e);
    uint16_t ink = down ? ACTIVE_INK : (menu ? RGB565(0xf1c894) : INK);
    const mask_t *label = &key_label;
    switch (key->key) {
    case RG_KEY_MENU:
        label = &menu_label;
        break;
    case RG_KEY_START:
        label = &start_label;
        break;
    case RG_KEY_SELECT:
        label = &select_label;
        break;
    }

    rounded(buffer, stride, x, cy - 11, width, SYSTEM_CAP_HEIGHT, corner_12, 12, SHADOW);
    rounded(buffer, stride, x, y, width, SYSTEM_CAP_HEIGHT, corner_12, 12, down ? INK : edge);
    rounded(buffer, stride, x + 2, y + 2, width - 4, SYSTEM_CAP_HEIGHT - 4, corner_10, 10, face);
    if (menu) {
        draw_mask(buffer, stride, cx - 28, y + SYSTEM_CAP_HEIGHT / 2, &menu_icon, face, ink, 0);
    }
    draw_mask(buffer, stride, cx + (menu ? 8 : 0), y + SYSTEM_CAP_HEIGHT / 2, label, face, ink, 0);
}

static void draw_action_pad(uint16_t *buffer, unsigned stride, unsigned y_origin, uint32_t held,
                            box86_touch_actions_t actions)
{
    bool compact = actions == BOX86_TOUCH_ABXY;
    const action_key_t *keys = compact ? action_keys_abxy : action_keys_ab;
    size_t count = compact ? sizeof(action_keys_abxy) / sizeof(action_keys_abxy[0])
                           : sizeof(action_keys_ab) / sizeof(action_keys_ab[0]);

    for (size_t i = 0; i < count; ++i) {
        draw_action(buffer, stride, y_origin, &keys[i], held, compact);
    }
}

static void draw_dpad(uint16_t *buffer, unsigned stride, unsigned y_origin, uint32_t held)
{
    for (size_t i = 0; i < sizeof(direction_keys) / sizeof(direction_keys[0]); ++i) {
        uint32_t key = direction_keys[i].key;
        draw_direction(buffer, stride, y_origin, &direction_keys[i], (held & key) == key);
    }
}

static const perf_glyph_t *find_perf_glyph(char ch)
{
    for (size_t i = 0; i < sizeof(perf_glyphs) / sizeof(perf_glyphs[0]); ++i) {
        if (perf_glyphs[i].ch == ch) {
            return &perf_glyphs[i];
        }
    }
    return NULL;
}

static unsigned measure_perf_text(const char *text)
{
    unsigned width = 0;
    for (const char *p = text; *p; ++p) {
        if (*p == ' ') {
            width += 4;
            continue;
        }
        const perf_glyph_t *g = find_perf_glyph(*p);
        if (g != NULL) {
            width += g->advance;
        }
    }
    return width;
}

static unsigned draw_perf_text(uint16_t *buffer, unsigned stride, unsigned x,
                               unsigned baseline_y, const char *text, uint16_t ink)
{
    uint16_t shades[17];
    for (unsigned i = 1; i < 16; ++i) {
        shades[i] = blend(PANEL, ink, i);
    }
    shades[16] = ink;

    for (const char *p = text; *p; ++p) {
        if (*p == ' ') {
            x += 4;
            continue;
        }
        const perf_glyph_t *g = find_perf_glyph(*p);
        if (g == NULL) {
            continue;
        }
        int gx = (int)x + g->left;
        int gy = (int)baseline_y - g->top;
        const uint8_t *cov = &perf_glyph_pixels[g->offset];
        for (unsigned r = 0; r < g->height; ++r) {
            uint16_t *row = buffer + (unsigned)(gy + (int)r) * stride + gx;
            for (unsigned c = 0; c < g->width; ++c) {
                unsigned alpha = *cov++;
                if (alpha != 0) {
                    row[c] = shades[alpha];
                }
            }
        }
        x += g->advance;
    }
    return x;
}

static void draw_perf_badge(uint16_t *buffer, unsigned stride, unsigned y_origin,
                            int fps, int busy, bool is_playing)
{
    enum {
        PERF_BASELINE_Y = 415,
    };

    char fps_num[8];
    char cpu_num[8];
    snprintf(fps_num, sizeof(fps_num), "%d", fps);
    snprintf(cpu_num, sizeof(cpu_num), "%d%%", busy);

    unsigned total_w = measure_perf_text(fps_num) + measure_perf_text(" FPS  CPU ") +
                       measure_perf_text(cpu_num);
    unsigned x = (BOX86_INPUT_WIDTH - total_w) / 2;
    unsigned baseline = PERF_BASELINE_Y - y_origin;

    uint16_t val_ink = !is_playing ? RGB565(0xaab6c2) :
                       fps >= 55   ? RGB565(0xa5ce99) :
                       fps >= 40   ? RGB565(0xe7b783) :
                                     RGB565(0xe8a194);
    uint16_t lbl_ink = RGB565(0x7c8995);

    x = draw_perf_text(buffer, stride, x, baseline, fps_num, val_ink);
    x = draw_perf_text(buffer, stride, x, baseline, " FPS  CPU ", lbl_ink);
    (void)draw_perf_text(buffer, stride, x, baseline, cpu_num, val_ink);
}

void box86_input_draw_overlay_region(uint16_t *buffer, unsigned stride, unsigned y_origin)
{
    if (!buffer || stride < BOX86_INPUT_WIDTH || !input_lock ||
        y_origin > BOX86_INPUT_OVERLAY_Y) {
        return;
    }

    rtos_lock_mutex(&input_lock);
    bool visible = overlay;
    bool show_perf = perf_enabled;
    bool is_playing = playing;
    int fps = perf_fps;
    int busy = perf_busy;
    uint32_t held = touch.held;
    box86_touch_direction_t direction = touch_direction;
    box86_touch_actions_t actions = touch_actions;
    int dx = stick_x;
    int dy = stick_y;
    rtos_unlock_mutex(&input_lock);

    unsigned base_y = BOX86_INPUT_OVERLAY_Y - y_origin;
    unsigned height = BOX86_INPUT_HEIGHT - BOX86_INPUT_OVERLAY_Y;

    if (!visible) {
        fill(buffer, stride, 0, base_y, BOX86_INPUT_WIDTH, height, 0);
        draw_system_key(buffer, stride, y_origin, &show_key, false);
        return;
    }

    fill(buffer, stride, 0, base_y, BOX86_INPUT_WIDTH, height, PANEL);
    draw_action_pad(buffer, stride, y_origin, held, actions);
    fill(buffer, stride, 0, base_y, BOX86_INPUT_WIDTH, 2, SHADOW);
    fill(buffer, stride, 0, base_y + 2, BOX86_INPUT_WIDTH, 1, RGB565(0x55616b));
    if (direction == BOX86_TOUCH_JOYSTICK) {
        draw_stick(buffer, stride, y_origin, dx, dy);
    } else {
        draw_dpad(buffer, stride, y_origin, held);
    }
    for (size_t i = 0; i < sizeof(system_keys) / sizeof(system_keys[0]); ++i) {
        draw_system_key(buffer, stride, y_origin, &system_keys[i],
                        (held & system_keys[i].key) != 0);
    }
    if (show_perf) {
        draw_perf_badge(buffer, stride, y_origin, fps, busy, is_playing);
    }
}

void box86_input_draw_overlay(uint16_t *buffer, unsigned stride)
{
    box86_input_draw_overlay_region(buffer, stride, 0);
}

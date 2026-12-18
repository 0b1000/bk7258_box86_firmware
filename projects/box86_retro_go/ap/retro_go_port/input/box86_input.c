#include "box86_input.h"

#include <stddef.h>
#include <os/os.h>

#include "../box86_display.h"
#include "box86_touch.h"
#include "rg_input.h"

#define VERTICAL_KEYS (RG_KEY_UP | RG_KEY_DOWN)
#define HORIZONTAL_KEYS (RG_KEY_LEFT | RG_KEY_RIGHT)

typedef struct {
    uint16_t x;
    uint16_t y;
    uint16_t width;
    uint16_t height;
    uint32_t key;
    const char *label;
} virtual_key_t;

/* Diagonal zones belong to both adjacent directions. */
static const virtual_key_t keys[] = {
    { 12, 350, 40, 40, RG_KEY_UP | RG_KEY_LEFT, NULL },
    { 54, 350, 40, 40, RG_KEY_UP, "UP" },
    { 96, 350, 40, 40, RG_KEY_UP | RG_KEY_RIGHT, NULL },
    { 12, 392, 40, 40, RG_KEY_LEFT, "L" },
    { 96, 392, 40, 40, RG_KEY_RIGHT, "R" },
    { 12, 434, 40, 40, RG_KEY_DOWN | RG_KEY_LEFT, NULL },
    { 54, 434, 40, 40, RG_KEY_DOWN, "DN" },
    { 96, 434, 40, 40, RG_KEY_DOWN | RG_KEY_RIGHT, NULL },
    { 145, 431, 79, 43, RG_KEY_SELECT, "SEL" },
    { 229, 431, 79, 43, RG_KEY_START, "START" },
    { 179, 350, 95, 39, RG_KEY_MENU, "MENU" },
    { 324, 400, 67, 72, RG_KEY_B, "B" },
    { 400, 382, 69, 72, RG_KEY_A, "A" },
};
static const virtual_key_t show_key = { 431, 443, 45, 34, 0, "KEY" };

typedef struct {
    uint32_t held;
    uint32_t pressed;
} input_state_t;

static beken_mutex_t input_lock;
static input_state_t touch;
static bool playing;
static bool overlay = true;
static bool touch_down;
static bool wait_for_release;

static bool contains(const virtual_key_t *key, const box86_touch_point_t *point)
{
    return point->x >= key->x && point->x < key->x + key->width &&
           point->y >= key->y && point->y < key->y + key->height;
}

static void submit_touch(const box86_touch_point_t *points, size_t count)
{
    rtos_lock_mutex(&input_lock);
    uint32_t previous = touch.held;
    bool old_overlay = overlay;
    touch_down = count != 0;
    if (!touch_down) {
        wait_for_release = false;
    }

    uint32_t held = 0;
    for (size_t i = 0; !wait_for_release && i < count; ++i) {
        if (!overlay && contains(&show_key, &points[i])) {
            overlay = true;
            wait_for_release = true;
            held = 0;
            break;
        }
        if (!overlay) {
            continue;
        }
        for (size_t j = 0; j < sizeof(keys) / sizeof(keys[0]); ++j) {
            if (contains(&keys[j], &points[i])) {
                held |= keys[j].key;
            }
        }
    }
    touch.pressed |= held & ~touch.held;
    touch.held = held;
    bool changed = held != previous || old_overlay != overlay;
    rtos_unlock_mutex(&input_lock);
    if (changed) {
        box86_display_refresh();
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
    uint32_t held = touch.held & ~(RG_KEY_MENU | RG_KEY_OPTION);
    uint32_t pressed = touch.pressed;
    touch.pressed = 0;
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
        touch = (input_state_t){0};
        wait_for_release = touch_down;
        if (!playing) {
            overlay = true;
        }
    }
    rtos_unlock_mutex(&input_lock);
    if (changed) {
        box86_display_refresh();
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
        touch = (input_state_t){0};
        wait_for_release = touch_down;
    }
    rtos_unlock_mutex(&input_lock);
    if (changed) {
        box86_display_refresh();
    }
}

bool box86_input_overlay_visible(void)
{
    if (!input_lock) {
        return true;
    }

    rtos_lock_mutex(&input_lock);
    bool visible = overlay;
    rtos_unlock_mutex(&input_lock);
    return visible;
}

/* 3 x 5 bitmap font for the virtual key labels. */
static uint16_t glyph(char c)
{
    switch (c) {
    case 'A': return 07557;
    case 'B': return 06565;
    case 'D': return 06556;
    case 'E': return 07467;
    case 'K': return 05565;
    case 'L': return 04447;
    case 'M': return 05755;
    case 'N': return 05775;
    case 'P': return 07564;
    case 'R': return 07565;
    case 'S': return 07437;
    case 'T': return 07222;
    case 'U': return 05557;
    case 'Y': return 05522;
    default: return 0;
    }
}

static void fill(uint16_t *buffer, unsigned stride, unsigned x, unsigned y,
                 unsigned width, unsigned height, uint16_t color)
{
    for (unsigned row = y; row < y + height; ++row) {
        for (unsigned column = x; column < x + width; ++column) {
            buffer[row * stride + column] = color;
        }
    }
}

static void draw_key(uint16_t *buffer, unsigned stride, const virtual_key_t *key,
                     uint32_t held)
{
    bool down = key->key && (held & key->key) == key->key;
    fill(buffer, stride, key->x, key->y, key->width, key->height, 0x39e7);
    fill(buffer, stride, key->x + 2, key->y + 2, key->width - 4, key->height - 4,
         down ? 0x05b7 : 0x18e5);
    if (!key->label) {
        return;
    }

    unsigned count = 0;
    while (key->label[count]) {
        ++count;
    }
    unsigned x = key->x + (key->width - (count * 12 - 3)) / 2;
    unsigned y = key->y + (key->height - 15) / 2;
    for (unsigned i = 0; i < count; ++i) {
        uint16_t bits = glyph(key->label[i]);
        for (unsigned row = 0; row < 5; ++row) {
            for (unsigned col = 0; col < 3; ++col) {
                if (bits & (1U << (14 - row * 3 - col))) {
                    fill(buffer, stride, x + i * 12 + col * 3, y + row * 3, 3, 3, 0xffff);
                }
            }
        }
    }
}

void box86_input_draw_overlay(uint16_t *buffer, unsigned stride)
{
    if (!buffer || stride < BOX86_INPUT_WIDTH || !input_lock) {
        return;
    }

    rtos_lock_mutex(&input_lock);
    bool visible = overlay;
    uint32_t held = touch.held;
    rtos_unlock_mutex(&input_lock);

    if (!visible) {
        draw_key(buffer, stride, &show_key, 0);
        return;
    }

    fill(buffer, stride, 0, BOX86_INPUT_OVERLAY_Y, BOX86_INPUT_WIDTH,
         BOX86_INPUT_HEIGHT - BOX86_INPUT_OVERLAY_Y, 0x0842);
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        draw_key(buffer, stride, &keys[i], held);
    }
}

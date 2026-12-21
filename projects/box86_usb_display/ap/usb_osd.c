#include "usb_osd.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <components/log.h>
#include <os/os.h>
#include "cli.h"
#include "lcd_backlight.h"
#include "usb_audio.h"
#include "usb_camera.h"
#include "usb_panel.h"
#include "usb_osd_art.h"

#define BRIGHTNESS_SHIFT 8
#define VOLUME_SHIFT 16
#define LEVEL_MASK 0x7fU
#define BRIGHTNESS_MIN 10U
#define CORNER_WIDTH (USB_PANEL_WIDTH * 3U / 10U)
#define CORNER_HEIGHT (USB_PANEL_HEIGHT * 3U / 10U)
#define CORNER_HOLD_MS 800U
#define CORNER_HOLD_SLOP 16
#define CARD_LEFT 24U
#define CARD_WIDTH (USB_PANEL_WIDTH - 2U * CARD_LEFT)
#define CARD_RADIUS 17U
#define STATUS_CARD_LEFT 46U
#define STATUS_CARD_WIDTH (USB_PANEL_WIDTH - 2U * STATUS_CARD_LEFT)
#define STATUS_CARD_HEIGHT 228U
#define STATUS_CARD_TOP ((USB_PANEL_HEIGHT - STATUS_CARD_HEIGHT) / 2U)
#define STATUS_ICON_SIZE 64U
#define DONE_LEFT 366U
#define DONE_TOP 26U
#define DONE_HEIGHT 48U
#define ROW_TOP 102U
#define ROW_HEIGHT 72U
#define BRIGHTNESS_TOP 260U
#define VOLUME_TOP 356U
#define SLIDER_HEIGHT 86U
#define SLIDER_LEFT 46U
#define SLIDER_WIDTH (USB_PANEL_WIDTH - 2U * SLIDER_LEFT)
#define CAMERA_AVAILABLE (1U << 3)

static uint32_t s_state = 100U << BRIGHTNESS_SHIFT;
static beken_mutex_t s_brightness_lock;

static uint32_t menu_state(void)
{
    return __atomic_load_n(&s_state, __ATOMIC_ACQUIRE);
}

uint32_t usb_osd_state(void)
{
    uint32_t state = menu_state();
    if (state & USB_OSD_MENU_OPEN) {
        state |= usb_audio_volume_percent() << VOLUME_SHIFT;
        if (usb_camera_available()) {
            state |= CAMERA_AVAILABLE;
        }
    }
    return state;
}

bool usb_osd_enabled(enum usb_osd_feature feature)
{
    return (menu_state() & (1U << feature)) != 0;
}

bool usb_osd_is_open(void)
{
    return (menu_state() & USB_OSD_MENU_OPEN) != 0;
}

static void set_state_bits(uint32_t mask, uint32_t value)
{
    uint32_t previous = menu_state();
    while ((previous & mask) != value) {
        uint32_t next = (previous & ~mask) | value;
        if (__atomic_compare_exchange_n(&s_state, &previous, next, false,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            usb_panel_refresh();
            break;
        }
    }
}

static bk_err_t set_brightness(unsigned int level)
{
    rtos_lock_mutex(&s_brightness_lock);
    bk_err_t ret = BK_OK;
    if (level != ((menu_state() >> BRIGHTNESS_SHIFT) & LEVEL_MASK)) {
        ret = bk_lcd_backlight_set_brightness(level);
        if (ret == BK_OK) {
            set_state_bits(LEVEL_MASK << BRIGHTNESS_SHIFT, level << BRIGHTNESS_SHIFT);
        }
    }
    rtos_unlock_mutex(&s_brightness_lock);
    return ret;
}

static void privacy_command(char *out, int size, int argc, char **argv)
{
    static const char *const features[] = {
        [USB_OSD_CAMERA] = "camera",
        [USB_OSD_MICROPHONE] = "mic",
    };
    if (argc == 1 || (argc == 2 && strcmp(argv[1], "status") == 0)) {
        uint32_t state = menu_state();
        snprintf(out, size, "camera=%s mic=%s brightness=%u volume=%u menu=%s\r\n",
                 !usb_camera_available() ? "unavailable" : (state & (1U << USB_OSD_CAMERA) ? "on" : "off"),
                 state & (1U << USB_OSD_MICROPHONE) ? "on" : "off",
                 (unsigned int)((state >> BRIGHTNESS_SHIFT) & LEVEL_MASK),
                 usb_audio_volume_percent(), state & USB_OSD_MENU_OPEN ? "open" : "closed");
        return;
    }
    if (argc == 3) {
        bool on = strcmp(argv[2], "on") == 0;
        if (on || strcmp(argv[2], "off") == 0) {
            for (unsigned int i = 0; i < USB_OSD_FEATURE_COUNT; ++i) {
                if (strcmp(argv[1], features[i]) == 0) {
                    if (i == USB_OSD_CAMERA && !usb_camera_available()) {
                        snprintf(out, size, "camera=unavailable\r\n");
                        return;
                    }
                    uint32_t mask = 1U << i;
                    set_state_bits(mask, on ? mask : 0);
                    snprintf(out, size, "%s=%s\r\n", features[i], on ? "on" : "off");
                    return;
                }
            }
            if (strcmp(argv[1], "menu") == 0) {
                set_state_bits(USB_OSD_MENU_OPEN, on ? USB_OSD_MENU_OPEN : 0);
                snprintf(out, size, "menu=%s\r\n", on ? "open" : "closed");
                return;
            }
        }
        size_t digits = strspn(argv[2], "0123456789");
        if (digits > 0 && digits <= 3 && argv[2][digits] == '\0') {
            unsigned int level = strtoul(argv[2], NULL, 10);
            if (level <= 100 && strcmp(argv[1], "volume") == 0) {
                usb_audio_set_volume_percent(level);
                snprintf(out, size, "volume=%u\r\n", usb_audio_volume_percent());
                return;
            }
            if (level >= BRIGHTNESS_MIN && level <= 100 && strcmp(argv[1], "brightness") == 0) {
                bk_err_t ret = set_brightness(level);
                if (ret != BK_OK) {
                    snprintf(out, size, "brightness error=%d\r\n", ret);
                    return;
                }
                snprintf(out, size, "brightness=%u\r\n", level);
                return;
            }
        }
    }
    snprintf(out, size, "privacy status | camera/mic/menu on/off | brightness 10-100 | volume 0-100\r\n");
}

bk_err_t usb_osd_init(void)
{
    static const struct cli_command command = { "privacy", "Control Box86 privacy settings", privacy_command };
    BK_RETURN_ON_ERR(rtos_init_mutex(&s_brightness_lock));
    int ret = cli_register_commands(&command, 1);
    if (ret != 0) {
        rtos_deinit_mutex(&s_brightness_lock);
        return BK_FAIL;
    }
    return BK_OK;
}

static void toggle_feature(unsigned int feature)
{
    __atomic_fetch_xor(&s_state, 1U << feature, __ATOMIC_ACQ_REL);
    usb_panel_refresh();
}

static unsigned int corner(const tp_data_t *point)
{
    unsigned int x = point->x_coordinate;
    unsigned int y = point->y_coordinate;
    unsigned int side;
    if (x < CORNER_WIDTH) {
        side = 0;
    } else if (x >= USB_PANEL_WIDTH - CORNER_WIDTH && x < USB_PANEL_WIDTH) {
        side = 1;
    } else {
        return 0;
    }
    if (y < CORNER_HEIGHT) {
        return 1U << side;
    }
    if (y >= USB_PANEL_HEIGHT - CORNER_HEIGHT && y < USB_PANEL_HEIGHT) {
        return 1U << (side + 2);
    }
    return 0;
}

static bool moved_from(const tp_data_t *point, const tp_data_t *start)
{
    return point->track_id != start->track_id ||
           abs((int)point->x_coordinate - start->x_coordinate) > CORNER_HOLD_SLOP ||
           abs((int)point->y_coordinate - start->y_coordinate) > CORNER_HOLD_SLOP;
}

static bool diagonal_held(const tp_data_t *first, const tp_data_t *second)
{
    static unsigned int held_diagonal;
    static tp_data_t start_top;
    static tp_data_t start_bottom;

    unsigned int diagonal = first != NULL && second != NULL ? corner(first) | corner(second) : 0;
    /* Corner bits are left-top, right-top, left-bottom, right-bottom. */
    if (diagonal != 0x09 && diagonal != 0x06) {
        held_diagonal = 0;
        return false;
    }

    const tp_data_t *top = first;
    const tp_data_t *bottom = second;
    if (first->y_coordinate > second->y_coordinate) {
        top = second;
        bottom = first;
    }
    if (diagonal != held_diagonal || moved_from(top, &start_top) || moved_from(bottom, &start_bottom)) {
        held_diagonal = diagonal;
        start_top = *top;
        start_bottom = *bottom;
    }
    if (top->timestamp - start_top.timestamp < CORNER_HOLD_MS) {
        return false;
    }
    held_diagonal = 0;
    return true;
}

static unsigned int slider_position(unsigned int x)
{
    if (x <= SLIDER_LEFT) {
        return 0;
    }
    if (x >= SLIDER_LEFT + SLIDER_WIDTH) {
        return 100;
    }
    return (x - SLIDER_LEFT) * 100U / SLIDER_WIDTH;
}

bool usb_osd_touch_frame(const tp_data_t *points, size_t count)
{
    static bool wait_release;
    static bool pressed;
    static unsigned int action;
    enum { NONE, CLOSE, TOGGLE_FIRST, BRIGHTNESS = TOGGLE_FIRST + USB_OSD_FEATURE_COUNT, VOLUME };

    unsigned int active = 0;
    const tp_data_t *first = NULL;
    const tp_data_t *point = NULL;
    for (size_t i = 0; i < count; ++i) {
        if (points[i].event == TP_EVENT_TYPE_DOWN || points[i].event == TP_EVENT_TYPE_MOVE) {
            point = &points[i];
            if (active == 0) {
                first = point;
            }
            ++active;
        }
    }

    if (wait_release) {
        wait_release = active != 0;
        return true;
    }

    uint32_t state = menu_state();
    if (!(state & USB_OSD_MENU_OPEN)) {
        pressed = false;
        action = NONE;
        if (diagonal_held(first, active == 2 ? point : NULL)) {
            wait_release = true;
            set_state_bits(USB_OSD_MENU_OPEN, USB_OSD_MENU_OPEN);
            BK_LOGI("usb_osd", "Opened by diagonal hold\r\n");
            return true;
        }
        return false;
    }

    diagonal_held(NULL, NULL);
    if (active == 0) {
        if (pressed && action == CLOSE) {
            set_state_bits(USB_OSD_MENU_OPEN, 0);
        } else if (pressed && action >= TOGGLE_FIRST && action < BRIGHTNESS) {
            toggle_feature(action - TOGGLE_FIRST);
        }
        pressed = false;
        action = NONE;
        return true;
    }
    if (active != 1) {
        pressed = true;
        action = NONE;
        return true;
    }

    unsigned int x = point->x_coordinate;
    unsigned int y = point->y_coordinate;
    if (!pressed) {
        pressed = true;
        if (x >= CARD_LEFT && x < CARD_LEFT + CARD_WIDTH) {
            if (x >= DONE_LEFT && y >= DONE_TOP && y < DONE_TOP + DONE_HEIGHT) {
                action = CLOSE;
            } else if (y >= ROW_TOP && y < ROW_TOP + USB_OSD_FEATURE_COUNT * ROW_HEIGHT &&
                       (y - ROW_TOP) % ROW_HEIGHT < ROW_HEIGHT - 7) {
                unsigned int feature = (y - ROW_TOP) / ROW_HEIGHT;
                if (feature != USB_OSD_CAMERA || usb_camera_available()) {
                    action = TOGGLE_FIRST + feature;
                }
            } else if (y >= BRIGHTNESS_TOP && y < BRIGHTNESS_TOP + SLIDER_HEIGHT) {
                action = BRIGHTNESS;
            } else if (y >= VOLUME_TOP && y < VOLUME_TOP + SLIDER_HEIGHT) {
                action = VOLUME;
            }
        }
    }
    if (action == VOLUME) {
        usb_audio_set_volume_percent(slider_position(x));
    } else if (action == BRIGHTNESS) {
        unsigned int level = BRIGHTNESS_MIN + slider_position(x) * (100U - BRIGHTNESS_MIN) / 100U;
        set_brightness(level);
    }
    return true;
}

#define RGB565(r, g, b) (((r) >> 3) << 11 | ((g) >> 2) << 5 | ((b) >> 3))

static const uint16_t background = RGB565(12, 17, 28);
static const uint16_t card = RGB565(24, 33, 49);
static const uint16_t card_border = RGB565(42, 54, 72);
static const uint16_t control = RGB565(39, 52, 75);
static const uint16_t text_color = RGB565(242, 248, 255);
static const uint16_t muted = RGB565(168, 184, 206);
static const uint16_t disabled_control = RGB565(46, 46, 46);
static const uint16_t disabled_text = RGB565(136, 136, 136);
static const uint16_t accent = RGB565(101, 231, 198);
static const uint16_t accent_surface = RGB565(23, 61, 61);

static void fill(uint16_t *pixels, unsigned int x, unsigned int y, unsigned int w, unsigned int h,
                 uint16_t color)
{
    uint32_t pair = (uint32_t)color | ((uint32_t)color << 16);
    for (unsigned int row = y; row < y + h; ++row) {
        uint16_t *line = pixels + row * USB_PANEL_WIDTH + x;
        unsigned int count = w;
        if (count != 0 && (((uintptr_t)line) & 3U) != 0U) {
            *line++ = color;
            --count;
        }
        uint32_t *line32 = (uint32_t *)line;
        unsigned int pairs = count >> 1;
        while (pairs-- != 0) {
            *line32++ = pair;
        }
        if ((count & 1U) != 0U) {
            *((uint16_t *)line32) = color;
        }
    }
}

static void rounded(uint16_t *pixels, unsigned int x, unsigned int y, unsigned int w,
                    unsigned int h, unsigned int r, uint16_t color)
{
    fill(pixels, x, y + r, w, h - 2 * r, color);
    for (unsigned int row = 0; row < r; ++row) {
        unsigned int inset = r;
        unsigned int dy = r - 1 - row;
        while (inset > 0 && (r - inset + 1) * (r - inset + 1) + dy * dy <= r * r) {
            --inset;
        }
        fill(pixels, x + inset, y + row, w - 2 * inset, 1, color);
        fill(pixels, x + inset, y + h - 1 - row, w - 2 * inset, 1, color);
    }
}

static uint16_t blend(uint16_t from, uint16_t to, unsigned int alpha)
{
    unsigned int red = ((from >> 11) * (3 - alpha) + (to >> 11) * alpha + 1) / 3;
    unsigned int green = (((from >> 5) & 63) * (3 - alpha) + ((to >> 5) & 63) * alpha + 1) / 3;
    unsigned int blue = ((from & 31) * (3 - alpha) + (to & 31) * alpha + 1) / 3;
    return red << 11 | green << 5 | blue;
}

static void draw_mask(uint16_t *pixels, unsigned int x, unsigned int y, const struct osd_mask *mask,
                      uint16_t under, uint16_t ink)
{
    uint16_t colors[] = {under, blend(under, ink, 1), blend(under, ink, 2), ink};
    unsigned int stride = (mask->width + 3U) / 4U;
    for (unsigned int row = 0; row < mask->height; ++row) {
        uint16_t *line = pixels + (y + row) * USB_PANEL_WIDTH + x;
        const uint8_t *data = mask->pixels + row * stride;
        for (unsigned int col = 0; col < mask->width; ++col) {
            unsigned int alpha = (data[col / 4] >> (6 - 2 * (col % 4))) & 3U;
            if (alpha != 0) {
                line[col] = colors[alpha];
            }
        }
    }
}

static void draw_card(uint16_t *pixels, unsigned int x, unsigned int y,
                      unsigned int width, unsigned int height)
{
    rounded(pixels, x, y, width, height, CARD_RADIUS, card_border);
    rounded(pixels, x + 1U, y + 1U, width - 2U, height - 2U, CARD_RADIUS - 1U, card);
}

static void draw_icon_tile(uint16_t *pixels, unsigned int x, unsigned int y, unsigned int size,
                           const struct osd_mask *icon, uint16_t surface, uint16_t ink)
{
    rounded(pixels, x, y, size, size, size * 3U / 10U, surface);
    draw_mask(pixels, x + (size - icon->width) / 2U, y + (size - icon->height) / 2U,
              icon, surface, ink);
}

static void draw_usb_status(uint16_t *pixels, bool waiting)
{
    const struct osd_mask *icon = waiting ? &display_icon_mask : &usb_plug_icon_mask;
    const struct osd_mask *heading = waiting ? &waiting_frame_mask : &disconnected_mask;
    const struct osd_mask *hint = waiting ? &display_hint_mask : &usb_connect_hint_mask;

    draw_card(pixels, STATUS_CARD_LEFT, STATUS_CARD_TOP, STATUS_CARD_WIDTH, STATUS_CARD_HEIGHT);
    draw_icon_tile(pixels, (USB_PANEL_WIDTH - STATUS_ICON_SIZE) / 2U, STATUS_CARD_TOP + 28U,
                   STATUS_ICON_SIZE, icon, waiting ? accent_surface : control, waiting ? accent : muted);
    draw_mask(pixels, (USB_PANEL_WIDTH - heading->width) / 2U, STATUS_CARD_TOP + 112U,
              heading, card, text_color);
    draw_mask(pixels, (USB_PANEL_WIDTH - hint->width) / 2U, STATUS_CARD_TOP + 164U,
              hint, card, muted);
}

static void percent(uint16_t *pixels, unsigned int right, unsigned int y, unsigned int level)
{
    right -= digit_masks[10]->width;
    draw_mask(pixels, right, y, digit_masks[10], card, accent);
    do {
        const struct osd_mask *digit = digit_masks[level % 10U];
        right -= digit->width + 3;
        draw_mask(pixels, right, y, digit, card, accent);
        level /= 10U;
    } while (level != 0);
}

static void slider(uint16_t *pixels, unsigned int y, const struct osd_mask *name,
                   const struct osd_mask *icon, unsigned int level, unsigned int min)
{
    draw_card(pixels, CARD_LEFT, y, CARD_WIDTH, SLIDER_HEIGHT);
    draw_icon_tile(pixels, 40, y + 10, 32, icon, control, muted);
    draw_mask(pixels, 79, y + 16, name, card, text_color);
    percent(pixels, 434, y + 20, level);

    unsigned int length = (level - min) * SLIDER_WIDTH / (100U - min);
    rounded(pixels, SLIDER_LEFT, y + 57, SLIDER_WIDTH, 8, 4, control);
    fill(pixels, SLIDER_LEFT, y + 57, length, 8, accent);
    rounded(pixels, SLIDER_LEFT + length - 10, y + 51, 20, 20, 10, accent);
}

void usb_osd_draw(uint16_t *pixels, uint32_t state)
{
    fill(pixels, 0, 0, USB_PANEL_WIDTH, USB_PANEL_HEIGHT, background);
    if (!(state & USB_OSD_MENU_OPEN)) {
        draw_usb_status(pixels, (state & USB_OSD_WAITING_FOR_FRAME) != 0);
        return;
    }

    static const struct osd_mask *const names[] = {
        [USB_OSD_CAMERA] = &camera_mask,
        [USB_OSD_MICROPHONE] = &microphone_mask,
    };
    static const struct osd_mask *const icons[] = {
        [USB_OSD_CAMERA] = &camera_icon_mask,
        [USB_OSD_MICROPHONE] = &microphone_icon_mask,
    };
    draw_icon_tile(pixels, CARD_LEFT, DONE_TOP, DONE_HEIGHT, &lock_icon_mask, accent_surface, accent);
    draw_mask(pixels, 87, DONE_TOP + 7, &title_mask, background, text_color);
    rounded(pixels, DONE_LEFT, DONE_TOP, CARD_LEFT + CARD_WIDTH - DONE_LEFT, DONE_HEIGHT, 14, control);
    draw_mask(pixels, DONE_LEFT + 23, DONE_TOP + 13, &done_mask, control, text_color);

    for (unsigned int i = 0; i < USB_OSD_FEATURE_COUNT; ++i) {
        unsigned int y = ROW_TOP + i * ROW_HEIGHT;
        bool available = i != USB_OSD_CAMERA || (state & CAMERA_AVAILABLE);
        bool enabled = available && (state & (1U << i));
        uint16_t inactive_bg = available ? control : disabled_control;
        uint16_t inactive_ink = available ? muted : disabled_text;
        uint16_t icon_bg = enabled ? accent_surface : inactive_bg;
        const struct osd_mask *status = available ? (enabled ? &on_mask : &off_mask) : &unavailable_mask;
        draw_card(pixels, CARD_LEFT, y, CARD_WIDTH, ROW_HEIGHT - 7);
        draw_icon_tile(pixels, 40, y + 13, 38, icons[i], icon_bg, enabled ? accent : inactive_ink);
        draw_mask(pixels, 93, y + 19, names[i], card, available ? text_color : disabled_text);
        draw_mask(pixels, 368U - status->width, y + 23, status, card, enabled ? accent : inactive_ink);
        rounded(pixels, 380, y + 17, 60, 30, 15, enabled ? accent : inactive_bg);
        rounded(pixels, enabled ? 413 : 384, y + 21, 22, 22, 11,
                enabled ? accent_surface : inactive_ink);
    }

    slider(pixels, BRIGHTNESS_TOP, &brightness_mask, &brightness_icon_mask,
           (state >> BRIGHTNESS_SHIFT) & LEVEL_MASK, BRIGHTNESS_MIN);
    slider(pixels, VOLUME_TOP, &volume_mask, &speaker_icon_mask,
           (state >> VOLUME_SHIFT) & LEVEL_MASK, 0);
}

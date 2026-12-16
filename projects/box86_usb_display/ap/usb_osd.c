#include "usb_osd.h"

#include <stdio.h>
#include <string.h>
#include <components/log.h>
#include "lcd_backlight.h"
#include "usb_audio.h"
#include "usb_panel.h"

#define FEATURE_MASK ((1U << USB_OSD_FEATURE_COUNT) - 1U)
#define BRIGHTNESS_SHIFT 8
#define VOLUME_SHIFT 16
#define LEVEL_MASK 0x7fU
#define BRIGHTNESS_MIN 10U
#define CORNER_WIDTH (USB_PANEL_WIDTH * 3U / 10U)
#define CORNER_HEIGHT (USB_PANEL_HEIGHT * 3U / 10U)
#define ROW_TOP 67U
#define ROW_HEIGHT 48U
#define BRIGHTNESS_TOP 320U
#define VOLUME_TOP 397U
#define SLIDER_LEFT 34U
#define SLIDER_WIDTH 412U

static uint32_t s_state = FEATURE_MASK | (100U << BRIGHTNESS_SHIFT);

static uint32_t menu_state(void)
{
    return __atomic_load_n(&s_state, __ATOMIC_ACQUIRE);
}

uint32_t usb_osd_state(void)
{
    uint32_t state = menu_state();
    if (state & USB_OSD_MENU_OPEN) {
        state |= usb_audio_volume_percent() << VOLUME_SHIFT;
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

static void set_state(uint32_t state)
{
    if (state != menu_state()) {
        __atomic_store_n(&s_state, state, __ATOMIC_RELEASE);
        usb_panel_refresh();
    }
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

    unsigned int mask = 0;
    unsigned int active = 0;
    const tp_data_t *point = NULL;
    for (size_t i = 0; i < count; ++i) {
        if (points[i].event == TP_EVENT_TYPE_DOWN || points[i].event == TP_EVENT_TYPE_MOVE) {
            point = &points[i];
            ++active;
            mask |= corner(point);
        }
    }

    if (wait_release) {
        wait_release = active != 0;
        return true;
    }

    uint32_t state = menu_state();
    if (!(state & USB_OSD_MENU_OPEN)) {
        if (active == 4 && mask == 0x0f) {
            wait_release = true;
            set_state(state | USB_OSD_MENU_OPEN);
            BK_LOGI("usb_osd", "Opened by four-corner touch\r\n");
            return true;
        }
        return false;
    }

    if (active == 0) {
        if (pressed && action == CLOSE) {
            set_state(state & ~USB_OSD_MENU_OPEN);
        } else if (pressed && action >= TOGGLE_FIRST && action < BRIGHTNESS) {
            set_state(state ^ (1U << (action - TOGGLE_FIRST)));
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
        if (x >= 369 && y < ROW_TOP) {
            action = CLOSE;
        } else if (y >= ROW_TOP && y < ROW_TOP + USB_OSD_FEATURE_COUNT * ROW_HEIGHT) {
            action = TOGGLE_FIRST + (y - ROW_TOP) / ROW_HEIGHT;
        } else if (y >= BRIGHTNESS_TOP && y < VOLUME_TOP) {
            action = BRIGHTNESS;
        } else if (y >= VOLUME_TOP) {
            action = VOLUME;
        }
    }
    if (action == VOLUME) {
        usb_audio_set_volume_percent(slider_position(x));
    } else if (action == BRIGHTNESS) {
        unsigned int level = BRIGHTNESS_MIN + slider_position(x) * (100U - BRIGHTNESS_MIN) / 100U;
        if (level != ((state >> BRIGHTNESS_SHIFT) & LEVEL_MASK) &&
            bk_lcd_backlight_set_brightness(level) == BK_OK) {
            set_state((state & ~(LEVEL_MASK << BRIGHTNESS_SHIFT)) | (level << BRIGHTNESS_SHIFT));
        }
    }
    return true;
}

/* Five-column glyphs for the labels and decimal percentages. */
static const uint8_t s_font[][5] = {
    {0x3e,0x51,0x49,0x45,0x3e}, {0,0x42,0x7f,0x40,0}, {0x42,0x61,0x51,0x49,0x46},
    {0x21,0x41,0x45,0x4b,0x31}, {0x18,0x14,0x12,0x7f,0x10}, {0x27,0x45,0x45,0x45,0x39},
    {0x3c,0x4a,0x49,0x49,0x30}, {0x01,0x71,0x09,0x05,0x03}, {0x36,0x49,0x49,0x49,0x36},
    {0x06,0x49,0x49,0x29,0x1e},
    {0x7e,0x11,0x11,0x11,0x7e}, {0x7f,0x49,0x49,0x49,0x36}, {0x3e,0x41,0x41,0x41,0x22},
    {0x7f,0x41,0x41,0x22,0x1c}, {0x7f,0x49,0x49,0x49,0x41}, {0x7f,0x09,0x09,0x09,0x01},
    {0x3e,0x41,0x49,0x49,0x7a}, {0x7f,0x08,0x08,0x08,0x7f}, {0,0x41,0x7f,0x41,0},
    {0x20,0x40,0x41,0x3f,0x01}, {0x7f,0x08,0x14,0x22,0x41}, {0x7f,0x40,0x40,0x40,0x40},
    {0x7f,0x02,0x0c,0x02,0x7f}, {0x7f,0x04,0x08,0x10,0x7f}, {0x3e,0x41,0x41,0x41,0x3e},
    {0x7f,0x09,0x09,0x09,0x06}, {0x3e,0x41,0x51,0x21,0x5e}, {0x7f,0x09,0x19,0x29,0x46},
    {0x46,0x49,0x49,0x49,0x31}, {0x01,0x01,0x7f,0x01,0x01}, {0x3f,0x40,0x40,0x40,0x3f},
    {0x1f,0x20,0x40,0x20,0x1f}, {0x3f,0x40,0x38,0x40,0x3f}, {0x63,0x14,0x08,0x14,0x63},
    {0x07,0x08,0x70,0x08,0x07}, {0x61,0x51,0x49,0x45,0x43},
    {0x63,0x13,0x08,0x64,0x63},
};

static void fill(uint16_t *pixels, unsigned int x, unsigned int y, unsigned int w, unsigned int h,
                 uint16_t color)
{
    for (unsigned int row = y; row < y + h; ++row) {
        uint16_t *line = pixels + row * USB_PANEL_WIDTH + x;
        for (unsigned int col = 0; col < w; ++col) {
            line[col] = color;
        }
    }
}

static void label(uint16_t *pixels, unsigned int x, unsigned int y, const char *text,
                  unsigned int scale, uint16_t color)
{
    for (; *text; ++text, x += 6U * scale) {
        char ch = *text;
        if (ch == ' ') {
            continue;
        }
        const uint8_t *letter = s_font[ch == '%' ? 36 :
                                      ch >= '0' && ch <= '9' ? ch - '0' : ch - 'A' + 10];
        for (unsigned int col = 0; col < 5; ++col) {
            for (unsigned int row = 0; row < 7; ++row) {
                if (letter[col] & (1U << row)) {
                    fill(pixels, x + col * scale, y + row * scale, scale, scale, color);
                }
            }
        }
    }
}

static void slider(uint16_t *pixels, unsigned int y, const char *name, unsigned int level,
                   unsigned int min)
{
    char value[6];
    snprintf(value, sizeof(value), "%u%%", level);
    label(pixels, SLIDER_LEFT, y + 6, name, 3, 0xffff);
    label(pixels, 376, y + 6, value, 3, 0x5e7f);
    unsigned int length = (level - min) * SLIDER_WIDTH / (100U - min);
    fill(pixels, SLIDER_LEFT, y + 45, SLIDER_WIDTH, 6, 0x39e7);
    fill(pixels, SLIDER_LEFT, y + 45, length, 6, 0x35fc);
    fill(pixels, SLIDER_LEFT + length - 7, y + 38, 14, 20, 0xdfff);
}

void usb_osd_draw(uint16_t *pixels, uint32_t state)
{
    if (!(state & USB_OSD_MENU_OPEN)) {
        memset(pixels, 0, USB_PANEL_FRAME_SIZE);
        return;
    }
    static const char *const names[] = { "DISPLAY", "TOUCH", "SPEAKER", "MICROPHONE", "CAMERA" };
    fill(pixels, 0, 0, USB_PANEL_WIDTH, USB_PANEL_HEIGHT, 0x1083);
    fill(pixels, 0, 0, USB_PANEL_WIDTH, 59, 0x1927);
    label(pixels, 24, 19, "BOX86 SETTINGS", 3, 0xffff);
    fill(pixels, 369, 8, 97, 41, 0x2572);
    label(pixels, 382, 19, "DONE", 3, 0xffff);
    for (unsigned int i = 0; i < USB_OSD_FEATURE_COUNT; ++i) {
        unsigned int y = ROW_TOP + i * ROW_HEIGHT;
        bool enabled = (state & (1U << i)) != 0;
        fill(pixels, 16, y, 448, 42, 0x1927);
        label(pixels, 33, y + 10, names[i], 3, 0xffff);
        fill(pixels, 363, y + 5, 87, 32, enabled ? 0x24b0 : 0x3187);
        label(pixels, 378, y + 10, enabled ? "ON" : "OFF", 3, 0xffff);
    }
    slider(pixels, BRIGHTNESS_TOP, "BRIGHTNESS", (state >> BRIGHTNESS_SHIFT) & LEVEL_MASK, BRIGHTNESS_MIN);
    slider(pixels, VOLUME_TOP, "VOLUME", (state >> VOLUME_SHIFT) & LEVEL_MASK, 0);
}

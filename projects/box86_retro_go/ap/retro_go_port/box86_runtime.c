#include "box86_runtime.h"

#include <string.h>
#include "rg_system.h"
#include "box86_input.h"

void box86_launcher_main(void);
void gbc_main(void);
void nes_main(void);

static struct {
    bool pending;
    char system[8];
    char path[RG_PATH_MAX];
    uint32_t flags;
} request;

void box86_retro_request(const char *partition, const char *system, const char *path, uint32_t flags)
{
    if (partition && !strcmp(partition, "retro-core") && system && path) {
        if (strlen(path) >= sizeof(request.path) || strlen(system) >= sizeof(request.system))
            return;
        strcpy(request.system, system);
        strcpy(request.path, path);
        request.flags = flags;
    } else {
        request.system[0] = '\0';
    }
    request.pending = true;
}

bool box86_retro_has_request(void)
{
    return request.pending;
}

bool box86_retro_launch_requested(void)
{
    if (!request.pending || !request.system[0]) {
        request.pending = false;
        return false;
    }

    rg_app_t *app = rg_system_get_app();
    const rg_app_t launcher = *app;
    char system[sizeof(request.system)];
    char path[sizeof(request.path)];
    strcpy(system, request.system);
    strcpy(path, request.path);
    request.pending = false;

    app->configNs = system;
    app->romPath = path;
    app->bootArgs = path;
    app->bootFlags = request.flags;
    app->saveSlot = (request.flags & RG_BOOT_SLOT_MASK) >> 4;
    app->isLauncher = false;
    app->frameskip = 0;

    box86_input_set_game_mode(true);
    rg_display_load_config();
    rg_display_clear(C_BLACK);
    rg_display_force_redraw();

    if (!strcmp(system, "gb") || !strcmp(system, "gbc"))
        gbc_main();
    else if (!strcmp(system, "nes"))
        nes_main();

    box86_input_set_game_mode(false);
    rg_settings_commit();
    *app = launcher;
    rg_display_load_config();
    rg_audio_set_sample_rate(app->sampleRate);
    rg_display_clear(C_BLACK);

    request.pending = false;
    return true;
}

void box86_retro_run(void)
{
    box86_launcher_main();
}

void box86_retro_apply_touch_layout(void)
{
    box86_touch_direction_t direction =
        rg_settings_get_number(NS_GLOBAL, BOX86_SETTING_TOUCH_DIRECTION, BOX86_TOUCH_DPAD) ==
        BOX86_TOUCH_JOYSTICK ? BOX86_TOUCH_JOYSTICK : BOX86_TOUCH_DPAD;
    box86_touch_actions_t actions =
        rg_settings_get_number(NS_GLOBAL, BOX86_SETTING_TOUCH_ACTIONS, BOX86_TOUCH_AB) ==
        BOX86_TOUCH_ABXY ? BOX86_TOUCH_ABXY : BOX86_TOUCH_AB;
    bool auto_hide =
        rg_settings_get_number(NS_GLOBAL, BOX86_SETTING_AUTO_HIDE_TOUCH, 1) != 0;
    bool perf_stats =
        rg_settings_get_number(NS_GLOBAL, BOX86_SETTING_PERF_STATS, 0) != 0;
    box86_input_set_touch_layout(direction, actions);
    box86_input_set_auto_hide(auto_hide);
    box86_input_set_perf_enabled(perf_stats);
}

uint32_t box86_retro_turbo_buttons(uint32_t keys, uint8_t phase[2])
{
    const uint32_t turbo[] = {RG_KEY_X, RG_KEY_Y};
    const uint32_t actions[] = {RG_KEY_B, RG_KEY_A};
    for (size_t i = 0; i < RG_COUNT(turbo); ++i) {
        if (keys & turbo[i]) {
            if (phase[i] < 2)
                keys |= actions[i];
            phase[i] = (phase[i] + 1) % 4;
        } else {
            phase[i] = 0;
        }
    }
    return keys & ~(RG_KEY_X | RG_KEY_Y);
}

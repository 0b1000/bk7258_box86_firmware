#include <bk_private/bk_init.h>
#include <common/bk_include.h>
#include <components/system.h>
#include <driver/pwr_clk.h>
#include <modules/pm.h>
#include <os/os.h>
#include <stdio.h>
#include "cli.h"
#include "box86_runtime.h"
#include "box86_storage.h"
#include "media_service.h"

static beken_thread_t retro_thread;
static void retro_cli(char *out, int length, int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        snprintf(out, length, "Usage: retro\r\n");
        return;
    }

    snprintf(out, length, "TF=%s heap=%u PSRAM=%u\r\n",
             box86_storage_ready() ? "ready" : "absent",
             (unsigned)rtos_get_free_heap_size(), (unsigned)rtos_get_psram_free_heap_size());
}

static const struct cli_command commands[] = {
    {"retro", "Show TF and memory status", retro_cli},
};

static void retro_main(beken_thread_arg_t arg)
{
    (void)arg;
    box86_retro_run();
    rtos_delete_thread(NULL);
}

int main(void)
{
    bk_init();
    media_service_init();
    cli_register_commands(commands, sizeof(commands) / sizeof(commands[0]));
    bk_pm_module_vote_psram_ctrl(PM_POWER_PSRAM_MODULE_NAME_APP,
                                 PM_POWER_MODULE_STATE_ON);

    if (rtos_create_thread(&retro_thread, 3, "retro-go", retro_main,
                           12 * 1024, 0) != BK_OK)
        BK_LOGE("retro-go", "Could not start Retro-Go task\r\n");

    return 0;
}

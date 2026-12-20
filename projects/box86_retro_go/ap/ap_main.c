#include <bk_private/bk_init.h>
#include <FreeRTOS.h>
#include <task.h>
#include <common/bk_include.h>
#include <components/system.h>
#include <driver/pwr_clk.h>
#include <modules/pm.h>
#include <os/os.h>
#include <stdio.h>
#include "cli.h"
#include "box86_display.h"
#include "box86_runtime.h"
#include "box86_storage.h"
#include "rg_display.h"
#include "media_service.h"

#define RETRO_TASK_STACK_BYTES (12 * 1024)
#define RETRO_TASK_NATIVE_PRIO (configMAX_PRIORITIES - 1 - 3)

static StackType_t retro_task_stack[RETRO_TASK_STACK_BYTES / sizeof(StackType_t)];
static StaticTask_t retro_task_tcb;
static beken_thread_t retro_thread;
static void retro_cli(char *out, int length, int argc, char **argv)
{
    (void)argv;
    if (argc != 1) {
        snprintf(out, length, "Usage: retro\r\n");
        return;
    }

    box86_display_stats_t ds;
    box86_display_get_stats(&ds);
    rg_display_counters_t rc = rg_display_get_counters();
    snprintf(out, length,
             "TF=%s heap=%u PSRAM=%u | disp sub=%lu fl=%lu ret=%lu rep=%lu inflight=%lu pres=%d | dma2d c=%lu f=%lu us=%llu | rg full=%u busy_us=%llu\r\n",
             box86_storage_ready() ? "ready" : "absent",
             (unsigned)rtos_get_free_heap_size(), (unsigned)rtos_get_psram_free_heap_size(),
             (unsigned long)ds.submit_count, (unsigned long)ds.flush_count,
             (unsigned long)ds.retire_count, (unsigned long)ds.replace_count,
             (unsigned long)ds.in_flight, ds.presented_idx,
             (unsigned long)ds.dma2d_copy_count, (unsigned long)ds.dma2d_fill_count,
             (unsigned long long)ds.dma2d_total_us,
             (unsigned)rc.fullFrames, (unsigned long long)rc.busyTime);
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
    bk_pm_module_vote_cpu_freq(PM_DEV_ID_CPU1, PM_CPU_FRQ_480M);

    retro_thread = (beken_thread_t)xTaskCreateStaticPinnedToCore(
        (TaskFunction_t)retro_main, "retro-go",
        (uint32_t)(sizeof(retro_task_stack) / sizeof(retro_task_stack[0])),
        NULL, RETRO_TASK_NATIVE_PRIO, retro_task_stack, &retro_task_tcb,
        tskNO_AFFINITY);
    if (retro_thread == NULL)
        BK_LOGE("retro-go", "Could not start Retro-Go task\r\n");

    return 0;
}

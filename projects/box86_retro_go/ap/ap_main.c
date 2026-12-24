#include <bk_private/bk_init.h>
#include <FreeRTOS.h>
#include <task.h>
#include <common/bk_include.h>
#include <components/system.h>
#include <driver/aon_rtc.h>
#include <driver/pwr_clk.h>
#include <modules/pm.h>
#include <os/os.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "cli.h"
#include "box86_display.h"
#include "box86_input.h"
#include "box86_runtime.h"
#include "box86_storage.h"
#include "usb_gamepad.h"
#include "rg_audio.h"
#include "rg_display.h"
#include "rg_system.h"
#include "media_service.h"

#define RETRO_TASK_STACK_BYTES (12 * 1024)
#define RETRO_TASK_NATIVE_PRIO (configMAX_PRIORITIES - 1 - 3)

static StackType_t retro_task_stack[RETRO_TASK_STACK_BYTES / sizeof(StackType_t)];
static StaticTask_t retro_task_tcb;
static beken_thread_t retro_thread;
static void retro_cli(char *out, int length, int argc, char **argv)
{
    if (argc >= 2 && strcmp(argv[1], "gp") == 0) {
        gamepad_state_t gp;
        usb_gamepad_get_state(&gp);
        snprintf(out, length,
                 "gp=%d proto=%d vid=%04x pid=%04x pkt=%lu btn=0x%05lx stick=(%d,%d) trig=(%u,%u)\r\n",
                 (int)gp.connected, (int)gp.proto,
                 (unsigned)gp.vid, (unsigned)gp.pid,
                 (unsigned long)gp.pkt_count,
                 (unsigned long)gp.buttons_pressed,
                 (int)gp.lx, (int)gp.ly,
                 (unsigned)gp.lt, (unsigned)gp.rt);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "lsusb") == 0) {
        usb_gamepad_dump_tree();
        snprintf(out, length, "OK\r\n");
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "rumble") == 0) {
        usb_gamepad_request_rumble(180, 180, 250);
        snprintf(out, length, "OK\r\n");
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "diag") == 0) {
        rg_display_counters_t rc = rg_display_get_counters();
        rg_audio_counters_t ac = rg_audio_get_counters();
        const rg_display_t *di = rg_display_get_info();
        const rg_app_t *app = rg_system_get_app();
        snprintf(out, length,
                 "fs=%d vp=%dx%d@%d,%d sc=%d flt=%d d=%u blk=%u aud=%u/%u sr=%d\r\n",
                 (int)box86_input_fullscreen_active(),
                 di->viewport.width, di->viewport.height, di->viewport.left, di->viewport.top,
                 (int)rg_display_get_scaling(), (int)rg_display_get_filter(),
                 (unsigned)rc.totalFrames, (unsigned)(rc.blockTime / 1000),
                 (unsigned)ac.totalSamples, (unsigned)(ac.busyTime / 1000),
                 app->sampleRate);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "d2") == 0) {
        box86_display_stats_t ds;
        box86_display_get_stats(&ds);
        snprintf(out, length,
                 "sub=%lu fl=%lu ret=%lu rep=%lu inf=%lu dc=%lu df=%lu\r\n",
                 (unsigned long)ds.submit_count, (unsigned long)ds.flush_count,
                 (unsigned long)ds.retire_count, (unsigned long)ds.replace_count,
                 (unsigned long)ds.in_flight,
                 (unsigned long)ds.dma2d_copy_count, (unsigned long)ds.dma2d_fill_count);
        return;
    }
    if (argc >= 2 && strcmp(argv[1], "clk") == 0) {
        uint32_t aud_cfg = *(volatile uint32_t *)0x478000c0UL;
        uint32_t aud_ext = *(volatile uint32_t *)0x47800060UL;
        uint32_t aud_frac = *(volatile uint32_t *)0x47800064UL;
        TaskHandle_t t_spk = xTaskGetHandle("spk_data_rd");
        TaskHandle_t t_disp = xTaskGetHandle("rg_display");
        TaskHandle_t t_lcd = xTaskGetHandle("retro_lcd");
        TaskHandle_t t_gp = xTaskGetHandle("usb_gp");
        TaskHandle_t t_tp = xTaskGetHandle("tp");
        TaskHandle_t t_rg = xTaskGetHandle("retro-go");
        snprintf(out, length,
                 "cfg=%08lx ext=%08lx frac=%08lx ms=%lu rtc=%lu p=s%ld,d%ld,l%ld,g%ld,t%ld,r%ld\r\n",
                 (unsigned long)aud_cfg, (unsigned long)aud_ext, (unsigned long)aud_frac,
                 (unsigned long)rtos_get_time(),
                 (unsigned long)(bk_aon_rtc_get_us() / 1000ULL),
                 t_spk ? (long)uxTaskPriorityGet(t_spk) : -1L,
                 t_disp ? (long)uxTaskPriorityGet(t_disp) : -1L,
                 t_lcd ? (long)uxTaskPriorityGet(t_lcd) : -1L,
                 t_gp ? (long)uxTaskPriorityGet(t_gp) : -1L,
                 t_tp ? (long)uxTaskPriorityGet(t_tp) : -1L,
                 t_rg ? (long)uxTaskPriorityGet(t_rg) : -1L);
        return;
    }
    if (argc >= 3 && strcmp(argv[1], "spkprio") == 0) {
        TaskHandle_t t_spk = xTaskGetHandle("spk_data_rd");
        int p = atoi(argv[2]);
        if (t_spk && p >= 1 && p < configMAX_PRIORITIES) {
            vTaskPrioritySet(t_spk, (UBaseType_t)p);
            snprintf(out, length, "spk_prio=%lu\r\n", (unsigned long)uxTaskPriorityGet(t_spk));
        } else {
            snprintf(out, length, "ERR\r\n");
        }
        return;
    }
    if (argc != 1) {
        snprintf(out, length, "Usage: retro [gp|lsusb|rumble|diag]\r\n");
        return;
    }

    box86_display_stats_t ds;
    box86_display_get_stats(&ds);
    rg_display_counters_t rc = rg_display_get_counters();
    unsigned rg_us = rc.fullFrames ? (unsigned)(rc.busyTime / rc.fullFrames) : 0;
    unsigned dma_op_us = (ds.dma2d_copy_count + ds.dma2d_fill_count)
                             ? (unsigned)(ds.dma2d_total_us / (ds.dma2d_copy_count + ds.dma2d_fill_count))
                             : 0;
    snprintf(out, length,
             "heap=%u sc=%d flt=%d rg=%u (%uus/f) | dc=%lu df=%lu dma=%luus/op\r\n",
             (unsigned)rtos_get_free_heap_size(),
             (int)rg_display_get_scaling(), (int)rg_display_get_filter(),
             (unsigned)rc.fullFrames, rg_us,
             (unsigned long)ds.dma2d_copy_count, (unsigned long)ds.dma2d_fill_count,
             (unsigned long)dma_op_us);
}

static const struct cli_command commands[] = {
    {"retro", "Show status or USB gamepad info [gp|lsusb|rumble]", retro_cli},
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

    if (usb_gamepad_start() != 0)
        BK_LOGE("retro-go", "Could not start USB gamepad task\r\n");

    retro_thread = (beken_thread_t)xTaskCreateStaticPinnedToCore(
        (TaskFunction_t)retro_main, "retro-go",
        (uint32_t)(sizeof(retro_task_stack) / sizeof(retro_task_stack[0])),
        NULL, RETRO_TASK_NATIVE_PRIO, retro_task_stack, &retro_task_tcb,
        tskNO_AFFINITY);
    if (retro_thread == NULL)
        BK_LOGE("retro-go", "Could not start Retro-Go task\r\n");

    return 0;
}

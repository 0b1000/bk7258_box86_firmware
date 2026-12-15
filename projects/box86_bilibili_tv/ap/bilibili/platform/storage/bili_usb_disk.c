/* SPDX-License-Identifier: Apache-2.0 */
#include "bili_usb_disk.h"
#include "bili_sd.h"

#include <components/cherryusb/usbd_core.h>
#include <components/cherryusb/usb_msc.h>
#include <components/log.h>
#include <driver/sd_card.h>
#include <components/usb.h>
#include <os/os.h>

#define MSC_IN  0x81
#define MSC_OUT 0x02
#define SECTOR_BYTES 512U
#define CBW_BYTES 31U
#define CSW_BYTES 13U

static const uint8_t descriptors[] = {
    USB_DEVICE_DESCRIPTOR_INIT(USB_2_0, 0, 0, 0, 0xffff, 0x7259, 0x0100, 1),
    USB_CONFIG_DESCRIPTOR_INIT((9 + MSC_DESCRIPTOR_LEN), 1, 1, USB_CONFIG_BUS_POWERED, 100),
    MSC_DESCRIPTOR_INIT(0, MSC_OUT, MSC_IN, 2),
    USB_LANGID_INIT(1033),
    12, USB_DESCRIPTOR_TYPE_STRING, 'B', 0, 'O', 0, 'X', 0, '8', 0, '6', 0,
    18, USB_DESCRIPTOR_TYPE_STRING, 'T', 0, 'F', 0, ' ', 0, 'C', 0, 'a', 0, 'r', 0, 'd', 0, ' ', 0,
    10, USB_DESCRIPTOR_TYPE_STRING, '7', 0, '2', 0, '5', 0, '9', 0,
#ifdef CONFIG_USB_HS
    10, USB_DESCRIPTOR_TYPE_DEVICE_QUALIFIER, 0, 2, 0, 0, 0, 64, 1, 0,
#endif
    0,
};

enum msc_stage { MSC_IDLE, MSC_CBW, MSC_IN_DATA, MSC_READ_DATA, MSC_WRITE_DATA, MSC_CSW, MSC_HALTED };
enum msc_io { IO_READ, IO_WRITE, IO_SYNC, IO_EJECT };

static struct {
    enum msc_stage stage;
    enum msc_io op;
    uint32_t sectors, lba, remaining, residue, epoch;
    uint32_t job_epoch;
    bool enabled, configured, io_busy, ejected;
    uint8_t sense, asc, status;
    uint8_t cbw[CBW_BYTES] __attribute__((aligned(4)));
    uint8_t csw[CSW_BYTES] __attribute__((aligned(4)));
    uint8_t data[SECTOR_BYTES] __attribute__((aligned(32)));
} disk;
static beken_semaphore_t io_ready;
static beken_mutex_t io_lock;
static struct usbd_interface interface;

static uint32_t read_be(const uint8_t *p, unsigned int len)
{
    uint32_t result = 0;
    while (len-- != 0) {
        result = (result << 8) | *p++;
    }
    return result;
}

static void write_be32(uint8_t *p, uint32_t value)
{
    for (unsigned int i = 0; i < 4; i++) {
        p[i] = value >> (24 - 8 * i);
    }
}

static void expect_cbw(void)
{
    if (disk.enabled && disk.configured && !disk.io_busy && disk.stage == MSC_IDLE) {
        disk.stage = MSC_CBW;
        usbd_ep_start_read(MSC_OUT, disk.cbw, sizeof(disk.cbw));
    }
}

static void send_csw(void)
{
    memcpy(disk.csw, "USBS", 4);
    for (unsigned int i = 0; i < 4; i++) {
        disk.csw[8 + i] = disk.residue >> (8 * i);
    }
    disk.csw[12] = disk.status;
    disk.stage = MSC_CSW;
    usbd_ep_start_write(MSC_IN, disk.csw, sizeof(disk.csw));
}

static void send_data(uint32_t bytes)
{
    if (disk.residue == 0) {
        send_csw();
        return;
    }
    if (!(disk.cbw[12] & 0x80U)) {
        disk.status = 1;
        disk.sense = 5;
        disk.asc = 0x24;
        usbd_ep_set_stall(MSC_OUT);
        send_csw();
        return;
    }
    bytes = MIN(bytes, disk.residue);
    disk.residue -= bytes;
    disk.stage = MSC_IN_DATA;
    usbd_ep_start_write(MSC_IN, disk.data, bytes);
}

static void fail_command(uint8_t sense, uint8_t asc)
{
    disk.sense = sense;
    disk.asc = asc;
    disk.status = 1;
    if (disk.residue != 0 && (disk.cbw[12] & 0x80)) {
        send_data(0);
    } else {
        if (disk.residue != 0) {
            usbd_ep_set_stall(MSC_OUT);
        }
        send_csw();
    }
}

static void queue_io(enum msc_io op)
{
    disk.op = op;
    disk.job_epoch = disk.epoch;
    disk.io_busy = true;
    rtos_set_semaphore(&io_ready);
}

static void transfer_blocks(bool write, uint32_t lba, uint32_t count)
{
    if (disk.ejected || !bili_sd_present()) {
        fail_command(2, 0x3a);
        return;
    }
    if (lba > disk.sectors || count > disk.sectors - lba) {
        fail_command(5, 0x21);
        return;
    }
    if (count > UINT32_MAX / SECTOR_BYTES || count * SECTOR_BYTES != disk.residue ||
        (disk.residue != 0 && ((disk.cbw[12] & 0x80) != 0) == write)) {
        fail_command(5, 0x24);
        return;
    }
    if (count == 0) {
        send_csw();
        return;
    }

    disk.lba = lba;
    disk.remaining = count;
    disk.stage = write ? MSC_WRITE_DATA : MSC_READ_DATA;
    if (write) {
        usbd_ep_start_read(MSC_OUT, disk.data, SECTOR_BYTES);
    } else {
        queue_io(IO_READ);
    }
}

static void decode_cbw(void)
{
    const uint8_t *cmd = disk.cbw + 15;
    const uint32_t requested = (uint32_t)disk.cbw[8] | ((uint32_t)disk.cbw[9] << 8) |
        ((uint32_t)disk.cbw[10] << 16) | ((uint32_t)disk.cbw[11] << 24);
    memcpy(disk.csw + 4, disk.cbw + 4, 4);
    disk.residue = requested;
    disk.status = 0;
    memset(disk.data, 0, 36);
    switch (cmd[0]) {
    case 0x00: /* TEST UNIT READY */
        if (disk.ejected || !bili_sd_present()) {
            fail_command(2, 0x3a);
        } else {
            send_csw();
        }
        break;
    case 0x03: /* REQUEST SENSE */
        disk.data[0] = 0x70;
        disk.data[2] = disk.sense;
        disk.data[7] = 10;
        disk.data[12] = disk.asc;
        disk.sense = 0;
        disk.asc = 0;
        send_data(MIN(18U, cmd[4]));
        break;
    case 0x12: /* INQUIRY */
        if (cmd[1] & 1U) {
            if (cmd[2] == 0) {
                disk.data[3] = 2;
                disk.data[5] = 0x80;
                send_data(MIN(6U, cmd[4]));
            } else if (cmd[2] == 0x80) {
                disk.data[1] = 0x80;
                disk.data[3] = 4;
                memcpy(disk.data + 4, "7259", 4);
                send_data(MIN(8U, cmd[4]));
            } else {
                fail_command(5, 0x24);
            }
            break;
        }
        disk.data[1] = 0x80;
        disk.data[2] = 4;
        disk.data[3] = 2;
        disk.data[4] = 31;
        memcpy(disk.data + 8, "BOX86   TF Card         1.00", 28);
        send_data(MIN(36U, cmd[4]));
        break;
    case 0x1a: /* MODE SENSE(6) */
        disk.data[0] = 3;
        send_data(MIN(4U, cmd[4]));
        break;
    case 0x5a: /* MODE SENSE(10) */
        disk.data[1] = 6;
        send_data(MIN(8U, read_be(cmd + 7, 2)));
        break;
    case 0x1b: /* START STOP UNIT */
        if ((cmd[4] & 3U) == 2U) {
            queue_io(IO_EJECT);
        } else {
            if (cmd[4] & 1U) {
                disk.ejected = false;
            }
            send_csw();
        }
        break;
    case 0x1e: /* PREVENT ALLOW MEDIUM REMOVAL */
        send_csw();
        break;
    case 0x23: /* READ FORMAT CAPACITIES */
    case 0x25: /* READ CAPACITY(10) */
        if (disk.ejected || !bili_sd_present()) {
            fail_command(2, 0x3a);
        } else if (cmd[0] == 0x23) {
            disk.data[3] = 8;
            write_be32(disk.data + 4, disk.sectors);
            disk.data[8] = 2;
            disk.data[10] = 2;
            send_data(MIN(12U, read_be(cmd + 7, 2)));
        } else {
            write_be32(disk.data, disk.sectors - 1);
            write_be32(disk.data + 4, SECTOR_BYTES);
            send_data(8);
        }
        break;
    case 0x28: /* READ(10) */
    case 0x2a: /* WRITE(10) */
        transfer_blocks(cmd[0] == 0x2a, read_be(cmd + 2, 4), read_be(cmd + 7, 2));
        break;
    case 0xa8: /* READ(12) */
    case 0xaa: /* WRITE(12) */
        transfer_blocks(cmd[0] == 0xaa, read_be(cmd + 2, 4), read_be(cmd + 6, 4));
        break;
    case 0x35: /* SYNCHRONIZE CACHE(10) */
    case 0x91: /* SYNCHRONIZE CACHE(16) */
        queue_io(IO_SYNC);
        break;
    default:
        fail_command(5, 0x20);
        break;
    }
}

static void out_complete(uint8_t ep, uint32_t bytes)
{
    (void)ep;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    if (disk.enabled && disk.configured) {
        if (disk.stage == MSC_CBW && !disk.io_busy) {
            if (bytes != CBW_BYTES || memcmp(disk.cbw, "USBC", 4) != 0 ||
                disk.cbw[13] != 0 || (disk.cbw[12] & 0x7fU) ||
                disk.cbw[14] == 0 || disk.cbw[14] > 16) {
                disk.stage = MSC_HALTED;
                usbd_ep_set_stall(MSC_IN);
                usbd_ep_set_stall(MSC_OUT);
            } else {
                decode_cbw();
            }
        } else if (disk.stage == MSC_WRITE_DATA && !disk.io_busy) {
            if (bytes == SECTOR_BYTES) {
                queue_io(IO_WRITE);
            } else {
                fail_command(5, 0x24);
            }
        }
    }
    GLOBAL_INT_RESTORE();
}

static void in_complete(uint8_t ep, uint32_t bytes)
{
    (void)ep;
    (void)bytes;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    if (disk.enabled && disk.configured) {
        if (disk.stage == MSC_READ_DATA && !disk.io_busy && disk.remaining != 0) {
            queue_io(IO_READ);
        } else if (disk.stage == MSC_READ_DATA || disk.stage == MSC_IN_DATA) {
            send_csw();
        } else if (disk.stage == MSC_CSW) {
            disk.stage = MSC_IDLE;
            expect_cbw();
        }
    }
    GLOBAL_INT_RESTORE();
}

static void usb_event(uint8_t event, void *arg)
{
    (void)arg;
    GLOBAL_INT_DECLARATION();
    GLOBAL_INT_DISABLE();
    if (event == USBD_EVENT_RESET || event == USBD_EVENT_DISCONNECTED || event == USBD_EVENT_ERROR) {
        disk.configured = false;
        disk.stage = MSC_IDLE;
        disk.epoch++;
    } else if (event == USBD_EVENT_CONFIGURED) {
        disk.configured = true;
        expect_cbw();
    }
    GLOBAL_INT_RESTORE();
}

static int class_request(struct usb_setup_packet *setup, uint8_t **data, uint32_t *len)
{
    static uint8_t max_lun;
    if (setup->bRequest == 0xfe && setup->bmRequestType == 0xa1 &&
        setup->wValue == 0 && setup->wLength == 1) {
        *data = &max_lun;
        *len = 1;
        return 0;
    }
    if (setup->bRequest == 0xff && setup->bmRequestType == 0x21 &&
        setup->wValue == 0 && setup->wLength == 0) {
        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        disk.epoch++;
        disk.stage = MSC_IDLE;
        expect_cbw();
        GLOBAL_INT_RESTORE();
        return 0;
    }
    return -1;
}

static void io_thread(void *arg)
{
    (void)arg;
    for (;;) {
        rtos_get_semaphore(&io_ready, BEKEN_WAIT_FOREVER);
        rtos_lock_mutex(&io_lock);
        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        bool live = disk.enabled && disk.configured && disk.job_epoch == disk.epoch;
        enum msc_io op = disk.op;
        uint32_t lba = disk.lba;
        bool final_write = disk.remaining == 1;
        GLOBAL_INT_RESTORE();

        int ret = -EIO;
        if (live && bili_sd_present()) {
            if (op == IO_READ) {
                ret = bk_sd_card_read_blocks(disk.data, lba, 1);
            } else if (op == IO_WRITE) {
                ret = bk_sd_card_write_blocks(disk.data, lba, 1);
                if (ret == 0 && final_write) {
                    ret = bk_sd_card_rw_sync();
                }
            } else {
                ret = bk_sd_card_rw_sync();
            }
        }
        GLOBAL_INT_DISABLE();
        disk.io_busy = false;
        if (live && disk.enabled && disk.configured && disk.job_epoch == disk.epoch) {
            if (ret != 0) {
                fail_command(3, op == IO_READ ? 0x11 : 0x0c);
            } else if (op == IO_READ || op == IO_WRITE) {
                disk.lba++;
                disk.remaining--;
                disk.residue -= SECTOR_BYTES;
                if (op == IO_READ) {
                    usbd_ep_start_write(MSC_IN, disk.data, SECTOR_BYTES);
                } else if (disk.remaining != 0) {
                    usbd_ep_start_read(MSC_OUT, disk.data, SECTOR_BYTES);
                } else {
                    send_csw();
                }
            } else {
                if (op == IO_EJECT) {
                    disk.ejected = true;
                }
                send_csw();
            }
        } else {
            expect_cbw();
        }
        GLOBAL_INT_RESTORE();
        rtos_unlock_mutex(&io_lock);
    }
}

int bili_usb_disk_set_enabled(bool enable)
{
    if (enable == disk.enabled) {
        return 0;
    }
    if (!enable) {
        GLOBAL_INT_DECLARATION();
        GLOBAL_INT_DISABLE();
        disk.enabled = false;
        disk.configured = false;
        disk.epoch++;
        GLOBAL_INT_RESTORE();
        rtos_lock_mutex(&io_lock);
        int ret = bk_usb_close();
        bk_sd_card_rw_sync();
        bk_sd_card_deinit();
        rtos_unlock_mutex(&io_lock);
        bili_sd_release_usb();
        return ret;
    }

    if (io_lock == NULL) {
        if (rtos_init_mutex(&io_lock) != BK_OK) {
            return -ENOMEM;
        }
        if (rtos_init_semaphore_ex(&io_ready, 1, 0) != BK_OK) {
            rtos_deinit_mutex(&io_lock);
            return -ENOMEM;
        }
        if (rtos_create_thread(NULL, 4, "bili_msc", io_thread, 3072, NULL) != BK_OK) {
            rtos_deinit_semaphore(&io_ready);
            rtos_deinit_mutex(&io_lock);
            return -ENOMEM;
        }
    }
    int ret = bili_sd_acquire_usb();
    if (ret != 0) {
        return ret;
    }
    if (bk_sd_card_init() != BK_OK) {
        bili_sd_release_usb();
        return -EIO;
    }
    disk.sectors = bk_sd_card_get_card_size();
    if (disk.sectors == 0) {
        bk_sd_card_deinit();
        bili_sd_release_usb();
        return -EIO;
    }

    (void)bk_usb_driver_init();
    static struct usbd_endpoint in = {.ep_addr = MSC_IN, .ep_cb = in_complete};
    static struct usbd_endpoint out = {.ep_addr = MSC_OUT, .ep_cb = out_complete};
    interface = (struct usbd_interface){
        .class_interface_handler = class_request,
        .notify_handler = usb_event,
    };
    usbd_desc_register(descriptors);
    usbd_add_interface(&interface);
    usbd_add_endpoint(&in);
    usbd_add_endpoint(&out);
    disk.stage = MSC_IDLE;
    disk.ejected = false;
    disk.enabled = true;
    ret = bk_usb_open(USB_DEVICE_MODE);
    if (ret != BK_OK) {
        disk.enabled = false;
        bk_sd_card_deinit();
        bili_sd_release_usb();
        return ret;
    }
    BK_LOGI("bili_usb", "TF exposed over USB MSC: %u sectors\r\n", (unsigned)disk.sectors);
    return 0;
}

bool bili_usb_disk_enabled(void)
{
    return disk.enabled;
}

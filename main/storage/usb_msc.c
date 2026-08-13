#include "usb_msc.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_vfs_fat.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "usb/msc_host.h"
#include "usb/msc_host_vfs.h"

static const char *TAG = "usb_msc";

#define MSC_TASK_CORE     0
#define MSC_TASK_PRIORITY 5
#define MSC_TASK_STACK    4096

static msc_host_device_handle_t s_device;
static msc_host_vfs_handle_t s_vfs;

typedef struct {
    bool connected;
    uint8_t address;
} msc_msg_t;

static QueueHandle_t s_queue;

static void mount_device(uint8_t address)
{

    const esp_vfs_fat_mount_config_t mount_config = {
        .format_if_mount_failed = false,
        .max_files = 3,
        .allocation_unit_size = 8192,
    };

    esp_err_t err = msc_host_install_device(address, &s_device);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "install device: %s", esp_err_to_name(err));
        s_device = NULL;
        return;
    }

    msc_host_device_info_t pre;
    if (msc_host_get_device_info(s_device, &pre) == ESP_OK) {
        ESP_LOGI(TAG, "device %04x:%04x, %" PRIu32 " sectors of %" PRIu32 " bytes",
                 pre.idVendor, pre.idProduct, pre.sector_count, pre.sector_size);
    }

    err = msc_host_vfs_register(s_device, USB_MSC_MOUNT_POINT, &mount_config, &s_vfs);
    if (err != ESP_OK) {

        ESP_LOGE(TAG, "mount %s: %s. The device is fine; run 'usb raw' to see "
                 "what filesystem is on it.", USB_MSC_MOUNT_POINT,
                 esp_err_to_name(err));
        s_vfs = NULL;

        uint8_t *sec = heap_caps_malloc(512, MALLOC_CAP_DEFAULT);
        if (sec != NULL) {
            if (msc_host_read_sector(s_device, 0, sec, 512) == ESP_OK
                && sec[450] == 0xee) {
                ESP_LOGE(TAG, "this stick is GPT-partitioned (protective MBR, "
                              "type 0xEE). FatFs reads MBR only. Reformat it as "
                              "MBR + FAT32 - diskpart: clean, convert mbr, "
                              "create partition primary, format fs=fat32 quick.");
            }
            free(sec);
        }
        return;
    }

    msc_host_device_info_t info;
    if (msc_host_get_device_info(s_device, &info) == ESP_OK) {
        ESP_LOGI(TAG, "mounted %s: %04x:%04x, %llu MB",
                 USB_MSC_MOUNT_POINT, info.idVendor, info.idProduct,
                 (unsigned long long)info.sector_count * info.sector_size / (1024 * 1024));
    } else {
        ESP_LOGI(TAG, "mounted %s", USB_MSC_MOUNT_POINT);
    }
}

static void unmount_device(void)
{
    if (s_vfs != NULL) {
        msc_host_vfs_unregister(s_vfs);
        s_vfs = NULL;
    }
    if (s_device != NULL) {
        msc_host_uninstall_device(s_device);
        s_device = NULL;
    }
    ESP_LOGI(TAG, "%s unmounted", USB_MSC_MOUNT_POINT);
}

static void msc_event_cb(const msc_host_event_t *event, void *arg)
{
    (void)arg;
    msc_msg_t msg;
    switch (event->event) {
    case MSC_DEVICE_CONNECTED:
        msg.connected = true;
        msg.address = event->device.address;
        break;
    case MSC_DEVICE_DISCONNECTED:
        msg.connected = false;
        msg.address = 0;
        break;
    default:
        return;
    }
    xQueueSend(s_queue, &msg, 0);
}

static void usb_msc_task(void *arg)
{
    (void)arg;
    for (;;) {
        msc_msg_t msg;
        if (xQueueReceive(s_queue, &msg, portMAX_DELAY) != pdTRUE) {
            continue;
        }
        if (msg.connected) {
            mount_device(msg.address);
        } else {

            unmount_device();
        }
    }
}

esp_err_t usb_msc_init(void)
{

    const msc_host_driver_config_t config = {
        .create_backround_task = true,      
        .task_priority = MSC_TASK_PRIORITY,
        .stack_size = MSC_TASK_STACK,
        .core_id = MSC_TASK_CORE,
        .callback = msc_event_cb,
        .callback_arg = NULL,
    };
    s_queue = xQueueCreate(4, sizeof(msc_msg_t));
    if (s_queue == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (xTaskCreatePinnedToCore(usb_msc_task, "usb_msc", 4096, NULL,
                                MSC_TASK_PRIORITY, NULL, MSC_TASK_CORE) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return msc_host_install(&config);
}

static const char *part_type_name(uint8_t t)
{
    switch (t) {
    case 0x00: return "empty";
    case 0x01: return "FAT12";
    case 0x04: case 0x06: case 0x0e: return "FAT16";
    case 0x0b: case 0x0c: return "FAT32";
    case 0x07: return "NTFS or exFAT";
    case 0x83: return "Linux";
    case 0xee: return "GPT protective";
    default:   return "other";
    }
}

void usb_msc_dump_sector0(void)
{
    if (s_device == NULL) {
        printf("usb: no device installed; nothing to read\n");
        return;
    }
    uint8_t *sec = heap_caps_malloc(512, MALLOC_CAP_DEFAULT);
    if (sec == NULL) {
        printf("usb: out of memory\n");
        return;
    }
    esp_err_t err = msc_host_read_sector(s_device, 0, sec, 512);
    if (err != ESP_OK) {
        printf("usb: read sector 0 failed: %s\n", esp_err_to_name(err));
        free(sec);
        return;
    }

    printf("usb: sector 0 signature %02x%02x %s\n", sec[510], sec[511],
           (sec[510] == 0x55 && sec[511] == 0xaa) ? "(valid)" : "(NOT 55AA)");
    printf("  OEM/jump  : %02x %02x %02x  '%.8s'\n", sec[0], sec[1], sec[2], &sec[3]);
    for (int i = 0; i < 4; i++) {
        const uint8_t *e = &sec[446 + i * 16];
        uint32_t lba = (uint32_t)e[8] | ((uint32_t)e[9] << 8)
                     | ((uint32_t)e[10] << 16) | ((uint32_t)e[11] << 24);
        uint32_t cnt = (uint32_t)e[12] | ((uint32_t)e[13] << 8)
                     | ((uint32_t)e[14] << 16) | ((uint32_t)e[15] << 24);
        if (e[4] == 0 && lba == 0 && cnt == 0) {
            continue;
        }
        printf("  partition %d: type 0x%02x (%s), lba %" PRIu32 ", %" PRIu32
               " sectors (%" PRIu32 " MB)\n",
               i, e[4], part_type_name(e[4]), lba, cnt, cnt / 2048);
    }
    free(sec);
}

bool usb_msc_mounted(void)
{
    return s_vfs != NULL;
}

void usb_msc_space(uint64_t *total, uint64_t *freeb)
{
    *total = 0;
    *freeb = 0;
    if (s_vfs == NULL) {
        return;
    }
    uint64_t t = 0, f = 0;
    if (esp_vfs_fat_info(USB_MSC_MOUNT_POINT, &t, &f) == ESP_OK) {
        *total = t;
        *freeb = f;
    }
}

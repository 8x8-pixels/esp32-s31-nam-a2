#include "uac_host.h"

#include <inttypes.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/queue.h"
#include "usb/uac_host.h"
#include "usb/usb_host.h"

#include "audio_pipeline.h"
#include "monitor.h"

static const char *TAG = "uac_host";

#define USB_HOST_TASK_PRIORITY 20
#define UAC_TASK_PRIORITY 18
#define TARGET_SAMPLE_FREQ 48000
#define TARGET_BIT_RESOLUTION 16

#define RX_BUFFER_SIZE 2048
#define RX_BUFFER_THRESHOLD 256
#define RX_STAGING_BYTES RX_BUFFER_SIZE

#define RX_MAX_FRAME_BYTES 4

#define RX_COMBINED_BYTES (RX_MAX_FRAME_BYTES + RX_STAGING_BYTES)

#define TX_PACKETS_PER_URB CONFIG_UAC_NUM_PACKETS_PER_URB
#define TX_URB_COUNT CONFIG_UAC_NUM_ISOC_URBS

#define TX_FRAMES_PER_PACKET (TARGET_SAMPLE_FREQ / 1000)

#define TX_URB_BYTES_STEREO (TX_PACKETS_PER_URB * TX_FRAMES_PER_PACKET * 2 * (int)sizeof(int16_t))

#define TX_BUFFER_SIZE 4096

#define TX_BUFFER_THRESHOLD (2 * TX_URB_BYTES_STEREO)

#define TX_CHUNK_MONO_BYTES (TX_URB_BYTES_STEREO / 2)
#define TX_PRIME_TIMEOUT_MS 100

typedef enum {
    UAC_EVT_DRIVER,
    UAC_EVT_DEVICE,
} uac_evt_group_t;

typedef struct {
    uac_evt_group_t group;
    union {
        struct {
            uint8_t addr;
            uint8_t iface_num;
            uac_host_driver_event_t event;
        } driver;
        struct {
            uac_host_device_handle_t handle;
            uac_host_device_event_t event;
        } device;
    };
} uac_evt_t;

static QueueHandle_t s_evt_queue;
static volatile bool s_usb_installed;
static audio_ring_t *s_input_ring;
static audio_ring_t *s_output_ring;
static TaskHandle_t s_audio_proc_task;

static uac_host_device_handle_t s_rx_handle;
static uac_host_device_handle_t s_tx_handle;
static uac_host_status_t s_status;

static uint8_t s_rx_combined[RX_COMBINED_BYTES];
static uint8_t s_rx_pending_len;

static int16_t s_rx_mono[RX_COMBINED_BYTES / sizeof(int16_t)];
static uint8_t s_rx_channel_index;

static uint8_t s_tx_mono_staging[TX_CHUNK_MONO_BYTES];
static uint8_t s_tx_out_staging[TX_CHUNK_MONO_BYTES * 2];

static bool select_stream_config(uac_host_device_handle_t handle, uac_host_stream_config_t *out)
{
    uac_host_dev_info_t info;
    if (uac_host_get_device_info(handle, &info) != ESP_OK) {
        return false;
    }

    for (uint8_t alt = 1; alt <= info.iface_alt_num; alt++) {
        uac_host_dev_alt_param_t p;
        if (uac_host_get_device_alt_param(handle, alt, &p) != ESP_OK) {
            continue;
        }
        bool freq_ok = false;
        if (p.sample_freq_type > 0) {
            for (int i = 0; i < p.sample_freq_type; i++) {
                if (p.sample_freq[i] == TARGET_SAMPLE_FREQ) {
                    freq_ok = true;
                    break;
                }
            }
        } else {
            freq_ok = (TARGET_SAMPLE_FREQ >= p.sample_freq_lower && TARGET_SAMPLE_FREQ <= p.sample_freq_upper);
        }
        if (freq_ok && p.bit_resolution == TARGET_BIT_RESOLUTION) {
            out->channels = p.channels;
            out->bit_resolution = p.bit_resolution;
            out->sample_freq = TARGET_SAMPLE_FREQ;
            out->flags = 0;
            return true;
        }
    }

    ESP_LOGW(TAG, "No exact %d Hz / %d-bit alt setting; using device default", TARGET_SAMPLE_FREQ,
             TARGET_BIT_RESOLUTION);
    uac_host_dev_alt_param_t p;
    if (uac_host_get_device_alt_param(handle, 1, &p) != ESP_OK) {
        return false;
    }
    out->channels = p.channels;
    out->bit_resolution = p.bit_resolution;
    out->sample_freq = p.sample_freq_type > 0 ? p.sample_freq[0] : p.sample_freq_lower;
    out->flags = 0;
    return true;
}

#define DEFAULT_VOLUME_PERCENT 80

static void unmute_and_set_volume(uac_host_device_handle_t handle, const char *label)
{
    esp_err_t err = uac_host_device_set_mute(handle, false);
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "%s: set_mute failed: %s", label, esp_err_to_name(err));
    }
    err = uac_host_device_set_volume(handle, DEFAULT_VOLUME_PERCENT);
    if (err != ESP_OK && err != ESP_ERR_NOT_SUPPORTED) {
        ESP_LOGW(TAG, "%s: set_volume failed: %s", label, esp_err_to_name(err));
    }
}

static void prime_tx_silence(uac_host_device_handle_t handle, uint32_t sample_freq, uint8_t channels)
{
    size_t urb_bytes = (size_t)TX_PACKETS_PER_URB * (sample_freq / 1000) * channels * sizeof(int16_t);
    size_t remaining = urb_bytes * (TX_URB_COUNT + 1);

    memset(s_tx_out_staging, 0, sizeof(s_tx_out_staging));
    while (remaining > 0) {
        size_t chunk = remaining < sizeof(s_tx_out_staging) ? remaining : sizeof(s_tx_out_staging);
        esp_err_t err = uac_host_device_write(handle, s_tx_out_staging, chunk, TX_PRIME_TIMEOUT_MS);
        if (err != ESP_OK) {
            ESP_LOGW(TAG, "TX silence priming failed: %s", esp_err_to_name(err));
            return;
        }
        remaining -= chunk;
    }
    ESP_LOGI(TAG, "TX primed with %u bytes of silence (%u B/URB)", (unsigned)(urb_bytes * (TX_URB_COUNT + 1)),
             (unsigned)urb_bytes);
}

static void uac_device_event_cb(uac_host_device_handle_t handle, const uac_host_device_event_t event, void *arg)
{
    (void)arg;
    uac_evt_t evt = {
        .group = UAC_EVT_DEVICE,
        .device = { .handle = handle, .event = event },
    };
    xQueueSend(s_evt_queue, &evt, 0);
}

static void uac_driver_event_cb(uint8_t addr, uint8_t iface_num, const uac_host_driver_event_t event, void *arg)
{
    (void)arg;
    uac_evt_t evt = {
        .group = UAC_EVT_DRIVER,
        .driver = { .addr = addr, .iface_num = iface_num, .event = event },
    };
    xQueueSend(s_evt_queue, &evt, 0);
}

static void handle_rx_connected(uint8_t addr, uint8_t iface_num)
{
    uac_host_device_config_t dev_config = {
        .addr = addr,
        .iface_num = iface_num,
        .buffer_size = RX_BUFFER_SIZE,
        .buffer_threshold = RX_BUFFER_THRESHOLD,
        .callback = uac_device_event_cb,
        .callback_arg = NULL,
    };

    uac_host_device_handle_t handle = NULL;
    if (uac_host_device_open(&dev_config, &handle) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open RX (guitar-in) device");
        return;
    }

    uac_host_stream_config_t stream_config;
    if (!select_stream_config(handle, &stream_config) || stream_config.bit_resolution != TARGET_BIT_RESOLUTION) {
        ESP_LOGE(TAG, "RX device has no usable %d-bit stream config", TARGET_BIT_RESOLUTION);
        uac_host_device_close(handle);
        return;
    }
    if (stream_config.channels != 1 && stream_config.channels != 2) {
        ESP_LOGE(TAG, "RX device reports unsupported channel count %u", stream_config.channels);
        uac_host_device_close(handle);
        return;
    }
    if (stream_config.channels == 2) {

        ESP_LOGI(TAG, "RX device reports 2 channels; using left channel only");
    }

    if (uac_host_device_start(handle, &stream_config) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start RX stream");
        uac_host_device_close(handle);
        return;
    }

    s_rx_handle = handle;
    s_rx_pending_len = 0;
    if (s_rx_channel_index >= stream_config.channels) {
        s_rx_channel_index = 0;
    }
    s_status.rx_connected = true;
    s_status.rx_sample_freq = stream_config.sample_freq;
    s_status.rx_channels = stream_config.channels;
    s_status.rx_bit_resolution = stream_config.bit_resolution;

    uac_host_dev_info_t dev_info;
    if (uac_host_get_device_info(handle, &dev_info) == ESP_OK) {
        s_status.vid = dev_info.VID;
        s_status.pid = dev_info.PID;
    }

    unmute_and_set_volume(handle, "RX");
    audio_pipeline_set_rx_connected(true);
    ESP_LOGI(TAG, "RX (guitar-in) connected: %" PRIu32 " Hz, %u ch, %u-bit", stream_config.sample_freq,
             stream_config.channels, stream_config.bit_resolution);
}

static void handle_tx_connected(uint8_t addr, uint8_t iface_num)
{
    uac_host_device_config_t dev_config = {
        .addr = addr,
        .iface_num = iface_num,
        .buffer_size = TX_BUFFER_SIZE,
        .buffer_threshold = TX_BUFFER_THRESHOLD,
        .callback = uac_device_event_cb,
        .callback_arg = NULL,
    };

    uac_host_device_handle_t handle = NULL;
    if (uac_host_device_open(&dev_config, &handle) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to open TX (headphone-out) device");
        return;
    }

    uac_host_stream_config_t stream_config;
    if (!select_stream_config(handle, &stream_config) || stream_config.bit_resolution != TARGET_BIT_RESOLUTION) {
        ESP_LOGE(TAG, "TX device has no usable %d-bit stream config", TARGET_BIT_RESOLUTION);
        uac_host_device_close(handle);
        return;
    }
    if (stream_config.channels != 1 && stream_config.channels != 2) {
        ESP_LOGE(TAG, "TX device reports unsupported channel count %u", stream_config.channels);
        uac_host_device_close(handle);
        return;
    }

    if (uac_host_device_start(handle, &stream_config) != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start TX stream");
        uac_host_device_close(handle);
        return;
    }

    s_tx_handle = handle;
    s_status.tx_connected = true;
    s_status.tx_sample_freq = stream_config.sample_freq;
    s_status.tx_channels = stream_config.channels;
    s_status.tx_bit_resolution = stream_config.bit_resolution;

    uac_host_dev_info_t dev_info;
    if (uac_host_get_device_info(handle, &dev_info) == ESP_OK) {
        s_status.vid = dev_info.VID;
        s_status.pid = dev_info.PID;
    }

    unmute_and_set_volume(handle, "TX");
    prime_tx_silence(handle, stream_config.sample_freq, stream_config.channels);
    audio_pipeline_set_tx_connected(true);
    ESP_LOGI(TAG, "TX (headphone-out) connected: %" PRIu32 " Hz, %u ch, %u-bit", stream_config.sample_freq,
             stream_config.channels, stream_config.bit_resolution);
}

static void handle_disconnected(uac_host_device_handle_t handle)
{
    if (handle == s_rx_handle) {
        s_rx_handle = NULL;
        s_status.rx_connected = false;
        audio_pipeline_set_rx_connected(false);
        ESP_LOGI(TAG, "RX (guitar-in) disconnected");
    } else if (handle == s_tx_handle) {
        s_tx_handle = NULL;
        s_status.tx_connected = false;
        audio_pipeline_set_tx_connected(false);
        ESP_LOGI(TAG, "TX (headphone-out) disconnected");
    }
    uac_host_device_close(handle);
}

static void handle_rx_done(void)
{
    if (s_rx_handle == NULL) {
        return;
    }

    uint32_t bytes_read = 0;
    esp_err_t err = uac_host_device_read(s_rx_handle, s_rx_combined + s_rx_pending_len,
                                         sizeof(s_rx_combined) - s_rx_pending_len, &bytes_read, 0);
    if (err != ESP_OK || bytes_read == 0) {
        return;
    }

    size_t total_bytes = (size_t)s_rx_pending_len + bytes_read;
    size_t frame_bytes = (size_t)s_status.rx_channels * sizeof(int16_t);
    size_t num_frames = total_bytes / frame_bytes;
    size_t used_bytes = num_frames * frame_bytes;

    const int16_t *frames = (const int16_t *)s_rx_combined;
    for (size_t i = 0; i < num_frames; i++) {
        s_rx_mono[i] = frames[i * s_status.rx_channels + s_rx_channel_index];
    }

    s_rx_pending_len = (uint8_t)(total_bytes - used_bytes);
    if (s_rx_pending_len > 0) {
        memcpy(s_rx_combined, s_rx_combined + used_bytes, s_rx_pending_len);
    }

    if (num_frames == 0) {
        return;
    }

    if (!audio_ring_write(s_input_ring, (const uint8_t *)s_rx_mono, num_frames * sizeof(int16_t))) {
        monitor_note_input_overrun();
        return;
    }

    if (s_audio_proc_task != NULL) {
        xTaskNotifyGive(s_audio_proc_task);
    }
}

static void handle_tx_done(void)
{
    if (s_tx_handle == NULL) {
        return;
    }

    bool have_data = audio_ring_read(s_output_ring, s_tx_mono_staging, sizeof(s_tx_mono_staging));
    if (!have_data) {
        monitor_note_output_underrun();
        memset(s_tx_mono_staging, 0, sizeof(s_tx_mono_staging));
    }

    size_t num_samples = sizeof(s_tx_mono_staging) / sizeof(int16_t);
    const int16_t *mono = (const int16_t *)s_tx_mono_staging;
    size_t out_bytes;

    if (s_status.tx_channels == 1) {
        memcpy(s_tx_out_staging, s_tx_mono_staging, sizeof(s_tx_mono_staging));
        out_bytes = sizeof(s_tx_mono_staging);
    } else {
        int16_t *stereo = (int16_t *)s_tx_out_staging;
        for (size_t i = 0; i < num_samples; i++) {
            stereo[2 * i] = mono[i];
            stereo[2 * i + 1] = mono[i];
        }
        out_bytes = num_samples * 2 * sizeof(int16_t);
    }

    if (uac_host_device_write(s_tx_handle, s_tx_out_staging, out_bytes, 0) != ESP_OK) {
        monitor_note_usb_transfer_error();
    }
}

esp_err_t uac_host_wait_installed(uint32_t timeout_ms)
{

    for (uint32_t waited = 0; waited < timeout_ms; waited += 10) {
        if (s_usb_installed) {
            return ESP_OK;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return s_usb_installed ? ESP_OK : ESP_ERR_TIMEOUT;
}

static void usb_host_task(void *arg)
{
    const usb_host_config_t host_config = {
        .skip_phy_setup = false,
        .intr_flags = ESP_INTR_FLAG_LOWMED,
    };

    ESP_ERROR_CHECK(usb_host_install(&host_config));
    ESP_LOGI(TAG, "USB Host installed");

    s_usb_installed = true;
    xTaskNotifyGive((TaskHandle_t)arg);

    while (true) {
        uint32_t event_flags;
        usb_host_lib_handle_events(portMAX_DELAY, &event_flags);
        if (event_flags & USB_HOST_LIB_EVENT_FLAGS_NO_CLIENTS) {
            ESP_ERROR_CHECK(usb_host_device_free_all());
            break;
        }
    }

    vTaskDelay(pdMS_TO_TICKS(10));
    ESP_ERROR_CHECK(usb_host_uninstall());
    vTaskDelete(NULL);
}

static void uac_task(void *arg)
{
    (void)arg;
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

    const uac_host_driver_config_t uac_config = {
        .create_background_task = true,
        .task_priority = UAC_TASK_PRIORITY,
        .stack_size = 4096,
        .core_id = 0,
        .callback = uac_driver_event_cb,
        .callback_arg = NULL,
    };
    ESP_ERROR_CHECK(uac_host_install(&uac_config));
    ESP_LOGI(TAG, "UAC class driver installed");

    uac_evt_t evt;
    while (xQueueReceive(s_evt_queue, &evt, portMAX_DELAY)) {
        if (evt.group == UAC_EVT_DRIVER) {
            switch (evt.driver.event) {
            case UAC_HOST_DRIVER_EVENT_RX_CONNECTED:
                handle_rx_connected(evt.driver.addr, evt.driver.iface_num);
                break;
            case UAC_HOST_DRIVER_EVENT_TX_CONNECTED:
                handle_tx_connected(evt.driver.addr, evt.driver.iface_num);
                break;
            default:
                break;
            }
        } else {
            switch (evt.device.event) {
            case UAC_HOST_DEVICE_EVENT_RX_DONE:
                handle_rx_done();
                break;
            case UAC_HOST_DEVICE_EVENT_TX_DONE:
                handle_tx_done();
                break;
            case UAC_HOST_DEVICE_EVENT_TRANSFER_ERROR:
                monitor_note_usb_transfer_error();
                break;
            case UAC_HOST_DRIVER_EVENT_DISCONNECTED:
                handle_disconnected(evt.device.handle);
                break;
            default:
                break;
            }
        }
    }
}

void uac_host_get_status(uac_host_status_t *out)
{
    *out = s_status;
}

void uac_host_set_rx_channel_index(uint8_t index)
{
    if (s_status.rx_channels > 0 && index >= s_status.rx_channels) {
        return;
    }
    s_rx_channel_index = index;
}

uint8_t uac_host_get_rx_channel_index(void)
{
    return s_rx_channel_index;
}

void uac_host_start(audio_ring_t *input_ring, audio_ring_t *output_ring, TaskHandle_t audio_proc_task_handle)
{
    s_input_ring = input_ring;
    s_output_ring = output_ring;
    s_audio_proc_task = audio_proc_task_handle;
    memset(&s_status, 0, sizeof(s_status));

    s_evt_queue = xQueueCreate(16, sizeof(uac_evt_t));

    TaskHandle_t uac_task_handle = NULL;
    xTaskCreatePinnedToCore(uac_task, "uac_task", 4096, NULL, UAC_TASK_PRIORITY, &uac_task_handle, 0);
    xTaskCreatePinnedToCore(usb_host_task, "usb_host_task", 4096, (void *)uac_task_handle, USB_HOST_TASK_PRIORITY,
                            NULL, 0);
}

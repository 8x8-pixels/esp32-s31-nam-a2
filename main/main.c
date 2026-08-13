#include <stdio.h>
#include <string.h>

#include "esp_chip_info.h"
#include "esp_console.h"
#include "esp_cpu.h"
#include "esp_flash.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include "audio_pipeline.h"
#include "audio_ring.h"
#include "console.h"
#include "monitor.h"
#include "uac_host.h"
#include "usb_msc.h"

static const char *TAG = "s31_nam";

#define BLOCK_SIZE_SAMPLES AUDIO_BLOCK_SAMPLES
#define BLOCK_SIZE_BYTES (BLOCK_SIZE_SAMPLES * sizeof(int16_t))

#define RING_CAPACITY_BYTES (BLOCK_SIZE_BYTES * 16)
#define DEADLINE_US AUDIO_BLOCK_DEADLINE_US

#define AUDIO_PROC_TASK_PRIORITY 24
#define AUDIO_PROC_TASK_CORE 1

static audio_ring_t s_input_ring;
static audio_ring_t s_output_ring;

static int status_command(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    esp_chip_info_t chip_info;
    uint32_t flash_size = 0;
    esp_err_t flash_ret = esp_flash_get_size(NULL, &flash_size);
    int64_t uptime_ms = esp_timer_get_time() / 1000;

    esp_chip_info(&chip_info);

    printf("S31-NAM status\n");
    printf("  uptime_ms: %lld\n", (long long)uptime_ms);
    printf("  cpu_cores: %d\n", chip_info.cores);
    printf("  chip_revision: %d\n", chip_info.revision);
    printf("  free_heap: %lu bytes\n", (unsigned long)esp_get_free_heap_size());

    if (flash_ret == ESP_OK) {
        printf("  flash_size: %lu MB\n", (unsigned long)(flash_size / (1024 * 1024)));
    } else {
        printf("  flash_size_error: %s\n", esp_err_to_name(flash_ret));
    }

    return 0;
}

static int restart_command(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    printf("Restarting...\n");
    fflush(stdout);
    esp_restart();
    return 0;
}

static void register_console_commands(void)
{
    const esp_console_cmd_t status_cmd = {
        .command = "status",
        .help = "Print S31-NAM board status",
        .hint = NULL,
        .func = &status_command,
    };
    const esp_console_cmd_t restart_cmd = {
        .command = "restart",
        .help = "Restart the board",
        .hint = NULL,
        .func = &restart_command,
    };

    ESP_ERROR_CHECK(esp_console_register_help_command());
    ESP_ERROR_CHECK(esp_console_cmd_register(&status_cmd));
    ESP_ERROR_CHECK(esp_console_cmd_register(&restart_cmd));
    console_register_commands();
}

static void start_console(void)
{
    esp_console_repl_t *repl = NULL;
    esp_console_repl_config_t repl_config = ESP_CONSOLE_REPL_CONFIG_DEFAULT();
#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    esp_console_dev_usb_serial_jtag_config_t dev_config = ESP_CONSOLE_DEV_USB_SERIAL_JTAG_CONFIG_DEFAULT();
#elif CONFIG_ESP_CONSOLE_UART
    esp_console_dev_uart_config_t uart_config = ESP_CONSOLE_DEV_UART_CONFIG_DEFAULT();
#endif

    repl_config.prompt = "s31-nam> ";
    repl_config.max_cmdline_length = 128;

    register_console_commands();

#if CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
    ESP_ERROR_CHECK(esp_console_new_repl_usb_serial_jtag(&dev_config, &repl_config, &repl));
#elif CONFIG_ESP_CONSOLE_UART
    ESP_ERROR_CHECK(esp_console_new_repl_uart(&uart_config, &repl_config, &repl));
#else
    ESP_ERROR_CHECK(esp_console_new_repl_stdio(&repl_config, &repl));
#endif
    ESP_ERROR_CHECK(esp_console_start_repl(repl));
}

static void audio_proc_task(void *arg)
{
    (void)arg;
    int16_t in_block[BLOCK_SIZE_SAMPLES];
    int16_t out_block[BLOCK_SIZE_SAMPLES];

    audio_pipeline_load();

    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);

        while (audio_ring_read(&s_input_ring, (uint8_t *)in_block, sizeof(in_block))) {

            const bool model_ran = audio_pipeline_is_running()
                                   && !audio_pipeline_is_bypass()
                                   && audio_pipeline_model_active();

            int64_t start_us = esp_timer_get_time();
            uint32_t start_cycles = esp_cpu_get_cycle_count();

            if (model_ran) {
                audio_pipeline_process(in_block, out_block, BLOCK_SIZE_SAMPLES);
            } else {
                memcpy(out_block, in_block, sizeof(in_block));
            }

            audio_pipeline_apply_volume(out_block, BLOCK_SIZE_SAMPLES);

            uint32_t cycles = esp_cpu_get_cycle_count() - start_cycles;
            int64_t elapsed_us = esp_timer_get_time() - start_us;
            monitor_note_block_processed(elapsed_us, cycles, model_ran);
            if (elapsed_us > DEADLINE_US) {
                monitor_note_deadline_miss();
            }

            if (!audio_ring_write(&s_output_ring, (uint8_t *)out_block, sizeof(out_block))) {
                monitor_note_output_overrun();
            }
        }
    }
}

void app_main(void)
{
    esp_chip_info_t chip_info;
    uint32_t flash_size = 0;

    esp_err_t nvs_ret = nvs_flash_init();
    if (nvs_ret == ESP_ERR_NVS_NO_FREE_PAGES || nvs_ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_ret);

    esp_chip_info(&chip_info);
    esp_err_t flash_ret = esp_flash_get_size(NULL, &flash_size);

    ESP_LOGI(TAG, "ESP32-S31 NAM A2 Full booting");
    ESP_LOGI(TAG, "CPU cores: %d, revision: %d", chip_info.cores, chip_info.revision);

    if (flash_ret == ESP_OK) {
        ESP_LOGI(TAG, "Flash size: %lu MB", (unsigned long)(flash_size / (1024 * 1024)));
    } else {
        ESP_LOGW(TAG, "Failed to read flash size: %s", esp_err_to_name(flash_ret));
    }

    audio_ring_init(&s_input_ring, RING_CAPACITY_BYTES);
    audio_ring_init(&s_output_ring, RING_CAPACITY_BYTES);

    ESP_LOGI(TAG, "Ring buffers: input %p, output %p", (void *)s_input_ring.data, (void *)s_output_ring.data);
    monitor_init();

    size_t heap_before = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    size_t largest_before =
        heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (audio_pipeline_init()) {
        ESP_LOGI(TAG, "NAM A2 Full arenas allocated; internal heap %u -> %u, "
                      "largest block %u -> %u; loading and prewarming on HP1",
                 (unsigned)heap_before,
                 (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT),
                 (unsigned)largest_before,
                 (unsigned)heap_caps_get_largest_free_block(
                     MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    } else {
        ESP_LOGE(TAG, "NAM A2 state unavailable; audio will pass through");
    }

    TaskHandle_t audio_proc_task_handle = NULL;
    xTaskCreatePinnedToCore(audio_proc_task, "audio_proc_task", 4096, NULL, AUDIO_PROC_TASK_PRIORITY,
                            &audio_proc_task_handle, AUDIO_PROC_TASK_CORE);

    uac_host_start(&s_input_ring, &s_output_ring, audio_proc_task_handle);

    esp_err_t msc_ret = uac_host_wait_installed(2000);
    if (msc_ret == ESP_OK) {
        msc_ret = usb_msc_init();
    }
    if (msc_ret != ESP_OK) {
        ESP_LOGW(TAG, "USB mass storage unavailable (%s); 'nam render' will not work",
                 esp_err_to_name(msc_ret));
    }

    ESP_LOGI(TAG, "Starting console. Type 'help', 'status', or 'stat'.");
    start_console();
}

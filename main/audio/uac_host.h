#pragma once

#include <stdbool.h>

#include "esp_err.h"
#include <stdint.h>

#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "audio_ring.h"

esp_err_t uac_host_wait_installed(uint32_t timeout_ms);

void uac_host_start(audio_ring_t *input_ring, audio_ring_t *output_ring,
                    TaskHandle_t audio_proc_task_handle);

typedef struct {
    bool rx_connected;
    uint32_t rx_sample_freq;
    uint8_t rx_channels;
    uint8_t rx_bit_resolution;

    bool tx_connected;
    uint32_t tx_sample_freq;
    uint8_t tx_channels;
    uint8_t tx_bit_resolution;

    uint16_t vid;
    uint16_t pid;
} uac_host_status_t;

void uac_host_get_status(uac_host_status_t *out);

void uac_host_set_rx_channel_index(uint8_t index);
uint8_t uac_host_get_rx_channel_index(void);

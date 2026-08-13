#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "esp_err.h"

#define USB_MSC_MOUNT_POINT "/usb"

esp_err_t usb_msc_init(void);

bool usb_msc_mounted(void);

void usb_msc_space(uint64_t *total, uint64_t *free);

void usb_msc_dump_sector0(void);

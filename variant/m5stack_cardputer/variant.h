// The official Cardputer ADV pins, minus the parts our own UI drives.
#pragma once
#include_next <variant.h>

#undef USE_ST7789
#undef HAS_SPI_TFT
#undef HAS_I2S
// The UI reads the battery and reports it through the bridge.
#define HAS_POWERBANK 1

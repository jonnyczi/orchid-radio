#ifndef Pins_Arduino_h
#define Pins_Arduino_h

#include "soc/soc_caps.h"
#include <stdint.h>

#define USB_VID 0x303a
#define USB_PID 0x1001

static const uint8_t TX = 43;
static const uint8_t RX = 44;
static const uint8_t SDA = 47;
static const uint8_t SCL = 48;
static const uint8_t SS = 41;
static const uint8_t MOSI = 38;
static const uint8_t MISO = 40;
static const uint8_t SCK = 39;

#endif

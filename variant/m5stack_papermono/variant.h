#pragma once
// M5Stack PaperMono (C153). Pins match src/bsp_papermono.h.

#define I2C_SDA 47
#define I2C_SCL 48

#define BUTTON_PIN 2 // upper side key, active low
#define BUTTON_NEED_PULLUP

#ifndef ORCHID_UI // Orchid Radio drives the buzzer itself
#define PIN_BUZZER 42
#endif

// variant.cpp reports the battery through this interface.
#define HAS_POWERBANK 1
// 100% to 0% in 10% steps. The last value is also the shutdown voltage, same as Orchid Radio's cutoff.
#define OCV_ARRAY 4150, 4050, 3990, 3890, 3800, 3720, 3660, 3610, 3560, 3500, 3450

// The e-paper uses SPI2, so the radio gets SPI3.
#define HW_SPI1_DEVICE

#define USE_SX1262
#define LORA_SCK 39
#define LORA_MISO 40
#define LORA_MOSI 38
#define LORA_CS 41
#define LORA_DIO0 RADIOLIB_NC
#define LORA_DIO1 5 // a real GPIO, so a packet can wake the CPU from light sleep
#define LORA_RESET RADIOLIB_NC // on the M5IOE1 expander, released in earlyInitVariant()

#define SX126X_CS LORA_CS
#define SX126X_DIO1 LORA_DIO1
#define SX126X_BUSY 21
#define SX126X_RESET LORA_RESET
#define SX126X_DIO2_AS_RF_SWITCH
#define SX126X_DIO3_TCXO_VOLTAGE 3.0
#define TCXO_OPTIONAL

#define HAS_GPS 0

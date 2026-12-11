#pragma once
//
// Board definitions — THE one place pins live. platformio.ini selects a board
// with a single -D; every pin/capability flows from this file. Adding a board =
// adding a section here (+ one env in platformio.ini).
//
// Presence IS the capability: consumers test `#ifdef KB_BL_PIN` /
// `#if defined(BOARD_HAS_GT911)` / `#if defined(TDECK_KB_ADDR)` — never the
// board name — so a section's contents directly drive what compiles in.
//
// Pins sourced from the Meshtastic variants (tlora-pager / t-deck /
// heltec_wireless_paper); see CLAUDE.md's hardware reference for the details.

// ---- LilyGo T-Deck Plus ------------------------------------------------------
// ESP32-S3 + SX1262 + ST7789 + GT911 touch + trackball + I2C keyboard MCU +
// I2S speaker (MAX98357A) + L76K GPS + ADC battery (no fuel gauge, no RTC, no PMU).
#if defined(HACKMESH_BOARD_TDECK)
#define BOARD_NAME "T-Deck Plus"
// radio: SX1262, SHARED SPI with display + SD (DIO2 = RF switch, DIO3 = TCXO)
#define HACKMESH_RADIO_SX1262 1
#define LORA_CS 9
#define LORA_DIO1 45
#define LORA_BUSY 13
#define LORA_RST 17
#define LORA_SCK 40
#define LORA_MISO 38
#define LORA_MOSI 41
#define LORA_SPI_SHARED 1
// GPS (Quectel L76K on the Plus — 9600 baud, NOT the T-Pager's 38400 u-blox;
// per LilyGo T-Deck UnitTest.ino SerialGPS.begin(9600,...)). Powered by the shared
// BOARD_POWERON rail (GPIO10 = KB_POWERON), so no separate GPS enable pin.
#define GPS_RX_PIN 44
#define GPS_TX_PIN 43
#define GPS_BAUDRATE 9600
// display: ST7789 via LovyanGFX + GT911 capacitive touch (I2C)
#define BOARD_LGFX_HEADER "lgfx_tdeck.h"
#define BOARD_HAS_GT911 1
// input: trackball — 4 direction lines + centre press; pulses like an encoder,
// MANY pulses per nudge, so nav steps are emitted every TB_STEP pulses
#define BOARD_HAS_TRACKBALL 1
#define TB_UP 3
#define TB_DOWN 15
#define TB_LEFT 1
#define TB_RIGHT 2
#define TB_STEP 4
#define ROTARY_PRESS 0    // trackball centre button = select (GPIO0)
// keyboard: self-contained I2C MCU that returns ASCII (modifiers resolved on it)
#define TDECK_KB_ADDR 0x55
// peripheral rail: GPIO10 powers keyboard / GPS / trackball / radio / display
#define KB_POWERON 10
// I2C bus
#define I2C_SDA_PIN 18
#define I2C_SCL_PIN 8
// audio: MAX98357A I2S amp straight to the speaker (no codec, no MCLK)
#define BOARD_HAS_I2S_AMP 1
#define I2S_BCK 7
#define I2S_WS 5
#define I2S_DOUT 6
// battery: ADC divider, ratio 2.11 (no BQ fuel gauge on this board)
#define BOARD_HAS_ADC_BATT 1
#define TDECK_BAT_ADC 4
// No charge-status chip. On USB the VBAT rail reads well above a full Li-ion
// cell (~5 V pass-through), so a reading at/above this = "on charger". Tune if
// a full battery on charge lands below it. (mV, after the ratio.)
#define TDECK_CHG_MV 4350
// microSD chip-select (shared SPI)
#define SD_CS 39
// other CS lines on the SD's SPI bus — sdcap deselects them before SD.begin
// so none holds the bus low during card init (WRONG pins here clobber the bus:
// on this board 38 = LORA_MISO, so the T-Pager's values broke SD + radio RX)
#define SD_CO_CS_1 12  // ST7789 display CS (lgfx_tdeck.h pin_cs)

// ---- Heltec Wireless Paper V2 -------------------------------------------------
// ESP32-S3 + SX1262 + 2.13" e-ink. Headless (no LVGL screen); the e-ink runs a
// scrolling log. No SD, no GPS, no PCF8563/BQ27220, no audio.
#elif defined(HACKMESH_BOARD_HELTEC_PAPER)
#define BOARD_NAME "Heltec Paper"
// radio: SX1262 on a DEDICATED SPI bus (e-ink is soft-SPI on 2/3 — no sharing)
#define HACKMESH_RADIO_SX1262 1
#define LORA_CS 8
#define LORA_DIO1 14
#define LORA_BUSY 13
#define LORA_RST 12
#define LORA_SCK 9
#define LORA_MISO 11
#define LORA_MOSI 10
// e-ink scrolling log (own soft-SPI) + VEXT power gate (active-low)
#define PIN_EINK_CS 4
#define PIN_EINK_DC 5
#define PIN_EINK_RES 6
#define PIN_EINK_BUSY 7
#define PIN_EINK_SCLK 3
#define PIN_EINK_MOSI 2
#define VEXT_ENABLE 45

// ---- LilyGo T-Pager (the bench board) ------------------------------------------
// ESP32-S3 + LR1121 (multi-band 433/868) + ST7796 + rotary encoder + TCA8418
// matrix keyboard + XL9555 rail expander + BQ27220 gauge + BQ25896 charger +
// PCF85063 RTC + ES8311 codec audio + u-blox GPS + microSD.
#elif defined(HACKMESH_BOARD_TPAGER)
#define BOARD_NAME "T-Pager"
// radio: LR1121, shares ONE SPI bus with the display + SD (LovyanGFX owns FSPI)
#define HACKMESH_RADIO_LR1121 1
#define LORA_CS 36
#define LORA_DIO1 14
#define LORA_BUSY 48
#define LORA_RST 47
#define LORA_SCK 35
#define LORA_MISO 33
#define LORA_MOSI 34
#define LORA_SPI_SHARED 1
// external radio on the nRF24 header (directional/Yagi antenna for DF)
#define EXT_LORA_CS 44
#define EXT_LORA_DIO1 9
#define EXT_LORA_BUSY 43
// GPS (u-blox MIA-M10Q)
#define GPS_RX_PIN 4
#define GPS_TX_PIN 12
#define GPS_BAUDRATE 38400
// display: ST7796 via LovyanGFX
#define BOARD_LGFX_HEADER "lgfx_pager.h"
// input: rotary encoder + TCA8418 matrix keyboard + USR1 button
#define ROTARY_A 40
#define ROTARY_B 41
#define ROTARY_PRESS 7
#define TCA8418_ADDR 0x34
#define USR_BTN 0         // USR1 quick-menu button (GPIO0, active-low)
#define KB_BL_PIN 46      // keyboard LED backlight (LEDC PWM)
// I2C bus
#define I2C_SDA_PIN 3
#define I2C_SCL_PIN 2
// XL9555 GPIO expander gates the peripheral rails (GPS / haptic / SD / amp)
#define BOARD_HAS_XL9555 1    // expander present (probing it elsewhere = NACK spam)
#define BOARD_HAS_GPS_GATE 1  // EXP_GPS_EN on the XL9555 = the UI's GPS toggle
// power management: BQ25896 charger + BQ27220 fuel gauge, PCF85063 RTC
#define BOARD_HAS_PMU 1
#define BOARD_HAS_RTC 1
// audio: ES8311 codec @ I2C 0x18, amp enable on XL9555 bit1
#define BOARD_HAS_ES8311 1
#define ES8311_ADDR 0x18
#define I2S_BCK 11
#define I2S_WS 18
#define I2S_DOUT 45
#define I2S_DIN 17
#define I2S_MCLK 10
// microSD chip-select (shared FSPI bus)
#define SD_CS 21
// other CS lines on the SD's SPI bus — sdcap deselects them before SD.begin
#define SD_CO_CS_1 38  // ST7796 display CS (lgfx_pager.h pin_cs)
#define SD_CO_CS_2 39  // NFC CS

// ---- Linux (CardputerZero / any Pi): LVGL over the kernel framebuffer ------
// No Arduino pins. Screen present; GPS/audio/SD/PMU/rotary/touch absent for now
// (added after the UI). radio is the CM0 SX1262 via the separate hm-radio HAL.
#elif defined(HACKMESH_BOARD_LINUX)
#define BOARD_NAME "Linux"
// display/input come from lv_drivers (fbdev /dev/fb0 + evdev event3), not LGFX.
// Dummy pin numbers so the ESP encoder/keyboard-matrix code in screen.cpp still
// COMPILES — it's dead on the Linux board (evdev provides input), but defining
// the macros avoids guarding every callback body.
#define ROTARY_A 0
#define ROTARY_B 0
#define ROTARY_PRESS 0
#define TCA8418_ADDR 0x34

// ---- generic ESP32-S3 devkit (fallback env) -------------------------------------
// No peripherals pinned out: radio.cpp's own #ifndef defaults give it the SX1276
// stub pins (it boots radio-less anyway), and pin-gated features compile out.
#else
#define BOARD_NAME "ESP32-S3"
#endif

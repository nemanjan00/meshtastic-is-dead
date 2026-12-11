// RadioLib HAL for the M5 CardputerZero (Raspberry Pi CM0) LoRa cap.
// SPI over /dev/spidev0.1 (hardware CE1 chip-select — so RadioLib's CS pin is a
// no-op), GPIO over /dev/gpiochip0 via the kernel gpio-cdev v2 uAPI (no libgpiod).
// DIO1 interrupt is delivered by a poll() thread on the line's edge-event fd.
#pragma once
#include <RadioLib.h>
#include <cstdint>
#include <string>
#include <map>
#include <thread>
#include <atomic>

class CM0Hal : public RadioLibHal {
public:
  // RadioLib "pin" = gpiochip0 line offset (BCM number). This sentinel means
  // "no GPIO — spidev drives CE1", used for the NSS/CS pin.
  static constexpr uint32_t NC = 0xFFFFFFFFu;

  CM0Hal(const char* spidev = "/dev/spidev0.1",
         const char* gpiochip = "/dev/gpiochip0",
         uint32_t spiHz = 2000000);
  ~CM0Hal();

  // --- pure virtuals ---
  void pinMode(uint32_t pin, uint32_t mode) override;
  void digitalWrite(uint32_t pin, uint32_t value) override;
  uint32_t digitalRead(uint32_t pin) override;
  void attachInterrupt(uint32_t interruptNum, void (*cb)(void), uint32_t mode) override;
  void detachInterrupt(uint32_t interruptNum) override;
  void delay(RadioLibTime_t ms) override;
  void delayMicroseconds(RadioLibTime_t us) override;
  RadioLibTime_t millis() override;
  RadioLibTime_t micros() override;
  long pulseIn(uint32_t pin, uint32_t state, RadioLibTime_t timeout) override;
  void spiBegin() override;
  void spiBeginTransaction() override;
  void spiTransfer(uint8_t* out, size_t len, uint8_t* in) override;
  void spiEndTransaction() override;
  void spiEnd() override;
  void init() override;
  void term() override;

  // --- optional ---
  void pullUpDown(uint32_t, bool, bool) {}  // lines carry bias on request

private:
  struct Line { int fd = -1; bool output = false; bool edge = false; };
  Line& ensureLine(uint32_t offset, bool output, bool edge);
  void closeLine(uint32_t offset);

  std::string spidevPath_, gpiochipPath_;
  uint32_t spiHz_;
  int spiFd_ = -1;
  int chipFd_ = -1;
  std::map<uint32_t, Line> lines_;

  std::thread irqThread_;
  std::atomic<bool> irqRun_{false};
  uint32_t irqOffset_ = NC;
  void (*irqCb_)(void) = nullptr;

  uint64_t t0us_;
};

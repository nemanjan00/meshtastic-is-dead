#include "cm0_hal.h"
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <poll.h>
#include <time.h>
#include <cstring>
#include <cerrno>
#include <cstdio>
#include <linux/gpio.h>
#include <linux/spi/spidev.h>

// GPIO mode/level/edge tokens RadioLib will hand back to us.
enum { M_IN = 0, M_OUT = 1, L_LOW = 0, L_HIGH = 1, E_RISING = 1, E_FALLING = 2 };

static uint64_t now_us() {
  struct timespec ts;
  clock_gettime(CLOCK_MONOTONIC, &ts);
  return (uint64_t)ts.tv_sec * 1000000ull + ts.tv_nsec / 1000;
}

CM0Hal::CM0Hal(const char* spidev, const char* gpiochip, uint32_t spiHz)
    : RadioLibHal(M_IN, M_OUT, L_LOW, L_HIGH, E_RISING, E_FALLING),
      spidevPath_(spidev), gpiochipPath_(gpiochip), spiHz_(spiHz) {
  t0us_ = now_us();
}

CM0Hal::~CM0Hal() { term(); }

void CM0Hal::init() {
  if (chipFd_ < 0) {
    chipFd_ = open(gpiochipPath_.c_str(), O_RDWR | O_CLOEXEC);
    if (chipFd_ < 0)
      fprintf(stderr, "gpiochip open %s: %s\n", gpiochipPath_.c_str(), strerror(errno));
  }
}

void CM0Hal::term() {
  detachInterrupt(irqOffset_);
  for (auto& kv : lines_) if (kv.second.fd >= 0) close(kv.second.fd);
  lines_.clear();
  if (spiFd_ >= 0) { close(spiFd_); spiFd_ = -1; }
  if (chipFd_ >= 0) { close(chipFd_); chipFd_ = -1; }
}

// --- gpio line management (gpio-cdev v2) ---
CM0Hal::Line& CM0Hal::ensureLine(uint32_t offset, bool output, bool edge) {
  auto it = lines_.find(offset);
  if (it != lines_.end()) {
    Line& ln = it->second;
    // widen the request if the new use needs output or edge that we lack
    if ((output && !ln.output) || (edge && !ln.edge)) {
      output = output || ln.output;
      edge = edge || ln.edge;
      closeLine(offset);
    } else {
      return ln;
    }
  }
  if (chipFd_ < 0) init();

  struct gpio_v2_line_request req;
  memset(&req, 0, sizeof(req));
  req.offsets[0] = offset;
  req.num_lines = 1;
  strncpy(req.consumer, "hackmesh", sizeof(req.consumer) - 1);
  req.config.flags = output ? GPIO_V2_LINE_FLAG_OUTPUT : GPIO_V2_LINE_FLAG_INPUT;
  if (edge) {
    req.config.flags = GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_EDGE_RISING;
  }
  if (ioctl(chipFd_, GPIO_V2_GET_LINE_IOCTL, &req) < 0 || req.fd < 0) {
    fprintf(stderr, "gpio request line %u: %s\n", offset, strerror(errno));
  }
  Line ln;
  ln.fd = req.fd;
  ln.output = output;
  ln.edge = edge;
  lines_[offset] = ln;
  return lines_[offset];
}

void CM0Hal::closeLine(uint32_t offset) {
  auto it = lines_.find(offset);
  if (it != lines_.end()) {
    if (it->second.fd >= 0) close(it->second.fd);
    lines_.erase(it);
  }
}

void CM0Hal::pinMode(uint32_t pin, uint32_t mode) {
  if (pin == NC) return;
  ensureLine(pin, mode == M_OUT, false);
}

void CM0Hal::digitalWrite(uint32_t pin, uint32_t value) {
  if (pin == NC) return;  // CE1 handled by spidev
  Line& ln = ensureLine(pin, true, false);
  struct gpio_v2_line_values v;
  v.mask = 1;
  v.bits = value ? 1 : 0;
  if (ioctl(ln.fd, GPIO_V2_LINE_SET_VALUES_IOCTL, &v) < 0)
    fprintf(stderr, "gpio set %u: %s\n", pin, strerror(errno));
}

uint32_t CM0Hal::digitalRead(uint32_t pin) {
  if (pin == NC) return 0;
  Line* ln;
  auto it = lines_.find(pin);
  if (it != lines_.end()) ln = &it->second;
  else ln = &ensureLine(pin, false, false);
  struct gpio_v2_line_values v;
  v.mask = 1;
  v.bits = 0;
  if (ioctl(ln->fd, GPIO_V2_LINE_GET_VALUES_IOCTL, &v) < 0) return 0;
  return v.bits & 1;
}

void CM0Hal::attachInterrupt(uint32_t interruptNum, void (*cb)(void), uint32_t /*mode*/) {
  uint32_t offset = interruptNum;  // pinToInterrupt is identity here
  detachInterrupt(irqOffset_);
  Line& ln = ensureLine(offset, false, true);  // input + rising edge events
  irqOffset_ = offset;
  irqCb_ = cb;
  irqRun_ = true;
  int evfd = ln.fd;
  irqThread_ = std::thread([this, evfd]() {
    struct pollfd pfd { evfd, POLLIN, 0 };
    while (irqRun_.load()) {
      int r = poll(&pfd, 1, 100);
      if (r > 0 && (pfd.revents & POLLIN)) {
        struct gpio_v2_line_event ev;
        while (read(evfd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
          if (irqCb_ && irqRun_.load()) irqCb_();
        }
      }
    }
  });
}

void CM0Hal::detachInterrupt(uint32_t /*interruptNum*/) {
  if (!irqRun_.load()) return;
  irqRun_ = false;
  if (irqThread_.joinable()) irqThread_.join();
  irqCb_ = nullptr;
  irqOffset_ = NC;
}

void CM0Hal::delay(RadioLibTime_t ms) {
  struct timespec ts { (time_t)(ms / 1000), (long)((ms % 1000) * 1000000L) };
  nanosleep(&ts, nullptr);
}
void CM0Hal::delayMicroseconds(RadioLibTime_t us) {
  struct timespec ts { (time_t)(us / 1000000), (long)((us % 1000000) * 1000L) };
  nanosleep(&ts, nullptr);
}
RadioLibTime_t CM0Hal::millis() { return (RadioLibTime_t)((now_us() - t0us_) / 1000); }
RadioLibTime_t CM0Hal::micros() { return (RadioLibTime_t)(now_us() - t0us_); }

long CM0Hal::pulseIn(uint32_t, uint32_t, RadioLibTime_t) { return 0; }  // unused by SX126x

// --- SPI (spidev, hardware CE1 CS) ---
void CM0Hal::spiBegin() {
  if (spiFd_ >= 0) return;
  spiFd_ = open(spidevPath_.c_str(), O_RDWR | O_CLOEXEC);
  if (spiFd_ < 0) {
    fprintf(stderr, "spidev open %s: %s\n", spidevPath_.c_str(), strerror(errno));
    return;
  }
  uint8_t mode = SPI_MODE_0, bits = 8;
  uint32_t speed = spiHz_;
  ioctl(spiFd_, SPI_IOC_WR_MODE, &mode);
  ioctl(spiFd_, SPI_IOC_WR_BITS_PER_WORD, &bits);
  ioctl(spiFd_, SPI_IOC_WR_MAX_SPEED_HZ, &speed);
}
void CM0Hal::spiBeginTransaction() {}
void CM0Hal::spiEndTransaction() {}

void CM0Hal::spiTransfer(uint8_t* out, size_t len, uint8_t* in) {
  if (spiFd_ < 0) spiBegin();
  struct spi_ioc_transfer tr;
  memset(&tr, 0, sizeof(tr));
  tr.tx_buf = (unsigned long)out;
  tr.rx_buf = (unsigned long)in;
  tr.len = len;
  tr.speed_hz = spiHz_;
  tr.bits_per_word = 8;
  if (ioctl(spiFd_, SPI_IOC_MESSAGE(1), &tr) < 1)
    fprintf(stderr, "spi xfer: %s\n", strerror(errno));
}
void CM0Hal::spiEnd() {
  if (spiFd_ >= 0) { close(spiFd_); spiFd_ = -1; }
}

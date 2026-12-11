// PipeWire audio for the Linux board — replaces the firmware's ES8311/I2S tone
// task. A persistent s16/mono/22050 PCM stream is piped to `pw-cat`, fed by a
// synth thread: audioTone() sets a steady sine (the DF direction-finding tone),
// audioPulse/PulseSquare/Melody queue timed segments, volume scales amplitude,
// mute silences. Output lands on PipeWire's default sink (the ES8389 codec).
#include "audio.h"

#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>

#include <csignal>
#include <fcntl.h>
#include <spawn.h>
#include <unistd.h>

extern char **environ;

namespace hm {
namespace {

constexpr int RATE = 22050;
constexpr int BUFN = 441;  // ~20 ms synth buffers

std::atomic<uint16_t> g_steadyHz{0};
std::atomic<uint8_t> g_vol{70};  // 0..100
std::atomic<bool> g_mute{false};
std::atomic<bool> g_run{false};

std::mutex g_qMu;
struct Seg { uint16_t hz; uint32_t samples; bool square; };
std::deque<Seg> g_q;

std::thread g_th;
int g_pipeW = -1;
pid_t g_child = -1;

void pushSeg(uint16_t hz, uint32_t ms, bool square) {
  std::lock_guard<std::mutex> lk(g_qMu);
  g_q.push_back({hz, (uint32_t)((uint64_t)ms * RATE / 1000), square});
}

void synthLoop() {
  double phase = 0.0;
  int16_t buf[BUFN];
  Seg cur{0, 0, false};
  bool haveCur = false;
  while (g_run.load()) {
    if (!haveCur || cur.samples == 0) {  // next segment, else the steady tone
      std::lock_guard<std::mutex> lk(g_qMu);
      if (!g_q.empty()) { cur = g_q.front(); g_q.pop_front(); haveCur = true; }
      else { cur = {g_steadyHz.load(), (uint32_t)BUFN, false}; haveCur = false; }
    }
    uint32_t take = (haveCur && cur.samples < (uint32_t)BUFN) ? cur.samples : (uint32_t)BUFN;
    double amp = g_mute.load() ? 0.0 : (g_vol.load() / 100.0) * 11000.0;
    uint16_t hz = cur.hz;
    bool square = cur.square;
    for (uint32_t i = 0; i < take; i++) {
      double s = 0.0;
      if (hz) {
        phase += 2.0 * M_PI * hz / RATE;
        if (phase > 2.0 * M_PI) phase -= 2.0 * M_PI;
        s = square ? (std::sin(phase) >= 0 ? 1.0 : -1.0) : std::sin(phase);
      }
      buf[i] = (int16_t)(amp * s);
    }
    if (haveCur) cur.samples -= take;
    if (g_pipeW >= 0) {
      ssize_t w = write(g_pipeW, buf, take * sizeof(int16_t));  // blocks -> paced by pw-cat
      (void)w;
    } else {
      usleep(take * 1000000ull / RATE);
    }
  }
}

}  // namespace

void audioBegin() {
  if (g_run.exchange(true)) return;  // idempotent
  int fds[2];
  if (pipe(fds) != 0) { g_run = false; return; }
  fcntl(fds[1], F_SETPIPE_SZ, 8192);  // small pipe -> low beep latency (~90 ms)
  posix_spawn_file_actions_t fa;
  posix_spawn_file_actions_init(&fa);
  posix_spawn_file_actions_adddup2(&fa, fds[0], STDIN_FILENO);
  posix_spawn_file_actions_addclose(&fa, fds[1]);
  const char *args[] = {"pw-cat", "--playback", "--rate=22050", "--channels=1",
                        "--format=s16", "--latency=40ms", "--raw", "-", nullptr};
  int rc = posix_spawnp(&g_child, "pw-cat", &fa, nullptr, (char *const *)args, environ);
  posix_spawn_file_actions_destroy(&fa);
  close(fds[0]);
  if (rc != 0) { close(fds[1]); g_run = false; return; }  // pw-cat missing -> silent
  g_pipeW = fds[1];
  signal(SIGPIPE, SIG_IGN);  // survive pw-cat dying
  g_th = std::thread(synthLoop);
  g_th.detach();  // process-lifetime worker; detach so exit doesn't std::terminate
}

void audioTone(uint16_t hz) { g_steadyHz = hz; }
void audioStop() {
  g_steadyHz = 0;
  std::lock_guard<std::mutex> lk(g_qMu);
  g_q.clear();
}
void audioPulse(uint16_t hz, uint16_t on, uint16_t off) {
  pushSeg(hz, on, false);
  if (off) pushSeg(0, off, false);
}
void audioPulseSquare(uint16_t hz, uint16_t on, uint16_t off) {
  pushSeg(hz, on, true);
  if (off) pushSeg(0, off, true);
}
void audioSetMute(bool on) { g_mute = on; }
bool audioMuted() { return g_mute.load(); }
void audioSetVolume(uint8_t pct) { g_vol = pct > 100 ? 100 : pct; }
uint8_t audioVolume() { return g_vol.load(); }
void audioMelody(const uint16_t *notes, const uint16_t *durs, int n) {
  for (int i = 0; i < n; i++) pushSeg(notes[i], durs[i], false);
}
void audioSetSpeaker(bool) {}      // single PipeWire sink on Linux
bool audioSpeaker() { return true; }

}  // namespace hm

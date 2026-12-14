// DeskBuddy live test: the real firmware (../src) on the simulated board, in
// real time, talking to the real server stack (docker compose in ../../server):
// UDP audio to the wake-word service, MQTT to Mosquitto, HTTP to n8n.
//
//   build/test_live <step> [<step> ...]
//     say:<file.wav>   play a recording into the microphone (wake word + request) and wait for the answer
//     ptt:<file.wav>   hold the button, play the recording, release, wait for the answer
//     alert:<seconds>  wait for a reminder to appear on the screen
//     tap              press the button briefly (dismiss / acknowledge)
//     run:<seconds>    just keep running
//     sh:<command>     run a shell command (for example to trigger something on the server)
//     shot:<name>      save the screen as <name>.pbm
// SIM_CLOCK=12:00 sets the device's clock (today, that time). The firmware stops listening
// for the wake word at night, so a test run after 11 pm needs it.
// Every step prints one line starting with RESULT; the exit code is the number of failed steps.
#include <Arduino.h>
#include "config.h"
#include "face.h"
#include "sim.h"

#include <unistd.h>
#include <functional>
#include <string>
#include <vector>

void setup();
void loop();

static const char* moodName(Mood m) {
  static const char* n[] = {"boot", "idle", "listening", "thinking", "speaking", "happy", "alert", "water", "error", "sleep"};
  return n[(int)m];
}
static void runFor(uint32_t ms) {
  uint64_t end = sim::nowMs() + ms;
  while (sim::nowMs() < end) loop();
}
static bool runUntil(const std::function<bool()>& cond, uint32_t maxMs) {
  uint64_t end = sim::nowMs() + maxMs;
  while (sim::nowMs() < end) {
    if (cond()) return true;
    loop();
  }
  return cond();
}
// Text after the last occurrence of `tag` in the serial log written since `from`.
static std::string lastLine(size_t from, const char* tag) {
  size_t p = sim::serialLog.rfind(tag);
  if (p == std::string::npos || p < from) return "";
  size_t s = p + strlen(tag), e = sim::serialLog.find('\n', s);
  return sim::serialLog.substr(s, e == std::string::npos ? e : e - s);
}

static int replies = 0;
static int reportVoice(const char* step, size_t logFrom, size_t playsFrom) {
  std::string reply = lastLine(logFrom, "[voice] reply: "), err = lastLine(logFrom, "[error] ");
  bool sent = sim::serialLog.find("[voice] sending", logFrom) != std::string::npos;
  double spoken = 0;
  for (size_t i = playsFrom; i < sim::plays.size(); i++)
    if (sim::plays[i].seconds() > spoken) {
      spoken = sim::plays[i].seconds();
      if (spoken > 0.5) sim::saveWav(sim::outDir + "/reply-" + std::to_string(replies + 1) + ".wav", sim::plays[i].pcm, sim::plays[i].rate);
    }
  if (spoken > 0.5) replies++;
  bool ok = sent && !reply.empty() && err.empty() && spoken > 0.5;
  printf("RESULT %s ok=%d sent=%d spoken_s=%.1f reply=\"%s\" error=\"%s\"\n", step, ok, sent, spoken, reply.c_str(), err.c_str());
  return ok ? 0 : 1;
}

int main(int argc, char** argv) {
  sim::realtime = true;
  sim::liveNet = true;
  if (getenv("SIM_OUT")) sim::outDir = getenv("SIM_OUT");
  sim::setBatteryVolts(3.95f);
  if (const char* c = getenv("SIM_CLOCK")) {
    int h = 12, mi = 0;
    sscanf(c, "%d:%d", &h, &mi);
    time_t t = time(nullptr);
    struct tm tm;
    localtime_r(&t, &tm);
    sim::setWallClock(tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, h, mi, 0);
  }
  sim::screenshot("live-00-start");   // also creates the output folder
  setup();
  runFor(4000);
  bool online = sim::pixel(100, 59);   // filled dot = Wi-Fi + MQTT
  printf("RESULT boot ok=%d mood=%s mqtt=%d\n", online && face::mood() == Mood::Idle, moodName(face::mood()), online);
  int failed = online ? 0 : 1;

  for (int i = 1; i < argc; i++) {
    std::string step = argv[i], arg;
    size_t colon = step.find(':');
    if (colon != std::string::npos) { arg = step.substr(colon + 1); step = step.substr(0, colon); }
    size_t logFrom = sim::serialLog.size(), playsFrom = sim::plays.size();

    if (step == "say" || step == "ptt") {
      std::vector<int16_t> pcm;
      uint32_t rate = 0;
      if (!sim::loadWav(arg, pcm, rate)) { printf("RESULT %s ok=0 error=\"cannot read %s\"\n", step.c_str(), arg.c_str()); failed++; continue; }
      pcm = sim::resampleTo16k(pcm, rate);
      uint32_t lenMs = (uint32_t)(pcm.size() / 16);
      if (step == "ptt") {
        sim::setButton(true);
        sim::after(lenMs + 500, [] { sim::setButton(false); });
        sim::micSay(pcm, 250);
      } else {
        sim::micSay(pcm, 300);
      }
      // loop() returns only when the whole exchange (listen, think, speak) is over
      runUntil([logFrom] {
        return sim::serialLog.find("[voice] reply: ", logFrom) != std::string::npos ||
               sim::serialLog.find("[error] ", logFrom) != std::string::npos;
      }, lenMs + 15000);
      runFor(500);
      failed += reportVoice(step.c_str(), logFrom, playsFrom);
    } else if (step == "alert") {
      bool got = runUntil([] { return face::mood() == Mood::Alert || face::mood() == Mood::Water; }, atoi(arg.c_str()) * 1000);
      runFor(400);
      sim::screenshot("live-alert-" + std::to_string(i));
      double spoken = 0;
      for (size_t k = playsFrom; k < sim::plays.size(); k++) spoken = std::max<double>(spoken, sim::plays[k].seconds());
      printf("RESULT alert ok=%d spoken_s=%.1f text=\"%s\"\n", got, spoken, lastLine(logFrom, "[alert] ").c_str());
      failed += got ? 0 : 1;
    } else if (step == "tap") {
      sim::setButton(true);
      sim::after(150, [] { sim::setButton(false); });
      runFor(1500);
      printf("RESULT tap ok=%d mood=%s\n", face::mood() == Mood::Idle, moodName(face::mood()));
      failed += face::mood() == Mood::Idle ? 0 : 1;
    } else if (step == "run") {
      runFor(atoi(arg.c_str()) * 1000);
      printf("RESULT run ok=1 mood=%s udp_packets=%llu\n", moodName(face::mood()), sim::udpPackets);
    } else if (step == "sh") {   // run a shell command at this point (e.g. trigger something on the server)
      int rc = system(arg.c_str());
      sim::nowMs();
      printf("RESULT sh ok=%d\n", rc == 0);
      failed += rc == 0 ? 0 : 1;
    } else if (step == "shot") {
      sim::screenshot(arg);
      printf("RESULT shot ok=1 file=%s/%s.pbm\n", sim::outDir.c_str(), arg.c_str());
    } else {
      printf("RESULT %s ok=0 error=\"unknown step\"\n", step.c_str());
      failed++;
    }
    fflush(stdout);
  }
  fflush(stdout);
  _exit(failed);
}

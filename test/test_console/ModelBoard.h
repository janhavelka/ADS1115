// The board of the PC test: a port with a clock of its own, a bus with one ADS1115 and the shipped console.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "../FakeAds1115.h"
#include "common/Ads1115Console.h"

/// Its clock is the one of the chip model, so conversions end while the console sleeps.
class ModelPort final : public testkit::Port {
 public:
  explicit ModelPort(FakeBus& chip) : chip_(chip) {
    framework = "pc";
    frameworkVersion = "1";
    target = "host";
  }
  int read() override {
    if (rx.empty() && nextInput) nextInput();
    if (rx.empty()) return NONE;
    const int c = static_cast<unsigned char>(rx[0]);
    rx.erase(0, 1);
    return c;
  }
  size_t write(const char* data, size_t size) override {
    out.append(data, size);
    return size;
  }
  uint32_t now() override { return chip_.nowMs; }
  void sleep() override { ++chip_.nowMs; }
  uint32_t random() override { return 0x5c1f09ae; }

  std::string rx, out;
  std::function<void()> nextInput;

 private:
  FakeBus& chip_;
};

class ModelBus final : public testkit::I2cBus {
 public:
  explicit ModelBus(FakeBus& chip) : chip_(chip) {}

  testkit::I2cResult transfer(uint8_t address, const uint8_t* tx, size_t txSize, uint8_t* rx, size_t rxSize, uint32_t limitMs) override {
    if (beforeTransfer) beforeTransfer(transfers);
    const bool fails = transfers - failFrom < failures;
    ++transfers;
    if (fails && !chipHears) return result(testkit::I2cCause::Timeout);
    if (isDead || (address == 0x0C && !chip_.alertAnswer)) return result(testkit::I2cCause::Error);
    const Status s = !txSize   ? fakeRead(address, rx, rxSize, limitMs, &chip_)
                     : rxSize ? fakeWriteRead(address, tx, txSize, rx, rxSize, limitMs, &chip_)
                              : fakeWrite(address, tx, txSize, limitMs, &chip_);
    if (address == 0x0C) chip_.alertAnswer = 0;
    return result(fails ? testkit::I2cCause::Timeout : s.ok() ? testkit::I2cCause::Ok : testkit::I2cCause::Error);
  }
  testkit::I2cResult probe(uint8_t address, uint32_t) override {
    return result(isDead ? testkit::I2cCause::Timeout : address == chip_.expectedAddress ? testkit::I2cCause::Ok : testkit::I2cCause::Nack);
  }
  testkit::I2cReset reset(bool) override { return {lines, 0}; }

  uint32_t transfers = 0;
  uint32_t failFrom = 0, failures = 0;  // these transfers end with a timeout
  bool chipHears = false;               // but the chip has taken them
  bool isDead = false;
  testkit::I2cLines lines = testkit::I2cLines::Free;
  std::function<void(uint32_t)> beforeTransfer;

 private:
  static testkit::I2cResult result(testkit::I2cCause cause) {
    testkit::I2cResult r;
    r.cause = cause;
    r.sent = true;
    r.maybeNack = cause == testkit::I2cCause::Error;
    r.raw = cause == testkit::I2cCause::Ok ? 0 : cause == testkit::I2cCause::Timeout ? 263 : -1;
    return r;
  }
  FakeBus& chip_;
};

/// Without colour, and with "\n" as line end.
inline std::string plain(const std::string& text) {
  std::string out;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '\x1b') i = text.find('m', i);
    else if (text[i] != '\r') out += text[i];
  }
  return out;
}
inline bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }

/// Console, driver, chip and board together.
struct Bench {
  FakeBus chip;
  ModelPort port{chip};
  ModelBus bus{chip};
  Ads1115Console console;
  std::string startText;
  bool echoes = false;  // shows the lines that are typed during a job, for the transcript

  explicit Bench(int alertPin = -1, bool isDead = false, testkit::I2cLines lines = testkit::I2cLines::Free, uint8_t address = 0x48)
      : console({port, bus, "0123456789abcdef0123456789abcdef01234567", "clean", alertPin, readAlertPin, address}) {
    current = this;
    chip.modelConversionState = true;
    chip.expectedAddress = address;
    chip.reg[0] = 8000;  // 0.5 V in the range of 2.048 V
    bus.isDead = isDead;
    bus.lines = lines;
    console.start();
    startText = say("");
  }

  /// Types the line and gives the answer. The other lines follow during the job, each one when the console is quiet.
  std::string say(const std::string& line, const std::vector<std::string>& during = {}) {
    if (!line.empty()) port.rx = line + "\n";
    return run(during, [this] { return port.out.size() > 1 && port.out.compare(port.out.size() - 2, 2, "> ") == 0; });
  }
  std::string say(const std::vector<std::string>& lines) {
    std::string text;
    for (const std::string& line : lines) text += say(line);
    return text;
  }
  /// The same from a program.
  std::string ask(const std::string& line, const std::vector<std::string>& during = {}) {
    const std::string end = " req=" + std::to_string(requests_ + 1) + " type=done ";
    port.rx = request(line) + "\n";
    std::vector<std::string> later;
    for (const std::string& text : during) later.push_back(request(text));
    return run(later, [this, end] { return has(port.out, end) && port.out.back() == '\n'; });
  }
  /// The main program goes on without input.
  void wait(uint32_t ms) {
    for (const uint32_t end = port.now() + ms; port.now() < end;) console.poll();
  }
  /// Settings in the chip, without the bit that says "idle".
  std::vector<uint16_t> settings() const { return {static_cast<uint16_t>(chip.reg[1] & ~cmd::MASK_OS), chip.reg[2], chip.reg[3]}; }

 private:
  std::string request(const std::string& line) {
    const std::string body = "@" + std::to_string(++requests_) + " 5c1f09ae " + line;
    char tail[12];
    std::snprintf(tail, sizeof tail, " *%08x", static_cast<unsigned>(testkit::crc32(0, body)));
    return body + tail;
  }
  template <class Finished>
  std::string run(std::vector<std::string> during, Finished&& finished) {
    size_t seen = 0;
    uint32_t quietSince = port.now();
    port.nextInput = [&] {
      if (port.out.size() != seen) seen = port.out.size(), quietSince = port.now();
      if (during.empty() || port.now() - quietSince < 40) return;
      quietSince = port.now();
      port.rx = during.front() + "\n";
      if (echoes) port.out += ">> " + port.rx;
      during.erase(during.begin());
    };
    size_t before = 0;
    do {
      before = port.out.size();
      console.poll();
    } while (!port.rx.empty() || port.out.size() != before || !finished());  // the end of a job comes with the next turn
    port.nextInput = nullptr;
    std::string text;
    std::swap(text, port.out);
    return plain(text);
  }
  /// Only the ready pulse is in the model: low when a conversion has ended.
  static bool readAlertPin(int, void*) {
    updateFakeConversionState(current->chip);
    return !(current->chip.reg[1] & cmd::MASK_OS);
  }

  static inline Bench* current = nullptr;
  unsigned requests_ = 0;
};

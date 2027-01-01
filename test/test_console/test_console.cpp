// The shipped console with the driver and a model of the chip.
#include <unity.h>

#include <algorithm>
#include <fstream>
#include <iterator>
#include <sstream>

#include "ModelBoard.h"
#include "common/Ads1115Bus.h"

using testkit::Row;

void setUp() {}
void tearDown() {}

namespace {

using Lines = std::vector<std::string>;

/// The message shows the end of the text, because there stands the end of the command.
void check(bool good, const std::string& what, const std::string& text = "") {
  if (!good) TEST_FAIL_MESSAGE((what + "\n" + text.substr(text.size() > 1200 ? text.size() - 1200 : 0)).c_str());
}
void checkHas(const std::string& text, const std::string& part, const std::string& what = "") { check(has(text, part), what + " wants: " + part, text); }
size_t count(const std::string& text, const std::string& part) {
  size_t n = 0;
  for (size_t at = 0; (at = text.find(part, at)) != std::string::npos; at += part.size()) ++n;
  return n;
}
std::string value(const std::string& text, const std::string& key) {
  const size_t at = text.rfind(key + "=");
  return at == std::string::npos ? "" : text.substr(at + key.size() + 1, text.find_first_of(", \n", at) - at - key.size() - 1);
}

// ---------------------------------------------------------------- files
const std::string HERE = std::string(__FILE__).substr(0, std::string(__FILE__).find_last_of("/\\") + 1);
const std::string ROOT = HERE + "../../";

std::string load(const std::string& name) {
  std::ifstream file(name, std::ios::binary);
  check(file.good(), "cannot read " + name);
  std::string text((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  text.erase(std::remove(text.begin(), text.end(), '\r'), text.end());
  return text;
}
Lines linesOf(const std::string& text) {
  Lines lines;
  std::istringstream in(text);
  for (std::string line; std::getline(in, line);) lines.push_back(line);
  return lines;
}

/// "> read" is a command, ">> cancel" is typed while it runs, sometimes behind a prompt.
struct Command {
  std::string line;
  Lines during;
};
std::vector<Command> storedCommands() {
  std::vector<Command> commands;
  for (const std::string& line : linesOf(load(HERE + "transcript.txt"))) {
    if (line.rfind(">> ", 0) == 0 || line.rfind("> >> ", 0) == 0) commands.back().during.push_back(line.substr(line.find(">> ") + 3));
    else if (line.rfind("> ", 0) == 0 && line.size() > 2) commands.push_back({line.substr(2), {}});
  }
  return commands;
}

// ---------------------------------------------------------------- table
bool isName(const Row& row, std::string_view name) { return name == row.name || testkit::detail::place(row.aliases, ',', name) >= 0; }
/// The rest of the line behind the name of the row, or false.
bool startsWithName(const Row& row, std::string_view line, std::string_view& rest) {
  rest = line;
  std::string_view name = testkit::detail::word(rest);
  if (std::string_view(row.name).find(' ') != std::string_view::npos) {
    testkit::detail::word(rest);
    name = line.substr(0, line.size() - rest.size());
  }
  return isName(row, name);
}
bool fits(const Row& row, std::string_view line) {
  std::string_view rest;
  if (!startsWithName(row, line, rest)) return false;
  if (testkit::needsConfirm(row.cls) && !testkit::detail::takeConfirm(rest)) return false;
  return row.builtin == Row::Builtin::Help || testkit::detail::firstWrong(row, rest) == 0;
}
std::vector<Row> table() {
  size_t count = 0;
  const Row* rows = Ads1115Console::table(count);
  return {rows, rows + count};
}
/// A line that works.
std::string sampleOf(const Row& row) {
  if (row.builtin == Row::Builtin::Color) return "color off";
  if (row.builtin == Row::Builtin::Help) return "help";
  if (row.sample[0]) return row.sample;
  return std::string(row.name) + (row.args[0] ? std::string(" ") + row.args : "") + (testkit::needsConfirm(row.cls) ? " confirm" : "");
}

// ---------------------------------------------------------------- what people and programs see
constexpr uint32_t TYPING_MS = 20;  // between two commands, so that a conversion ends

void test_the_session_is_as_stored() {
  Bench b;
  b.echoes = true;
  b.chip.alertAnswer = 0x91;  // 0x48, above the high limit
  std::string text = b.startText;
  for (const Command& c : storedCommands()) {
    text += c.line + "\n" + b.say(c.line, c.during);
    b.wait(TYPING_MS);
  }
  if (text + "\n" == load(HERE + "transcript.txt")) return;
  std::ofstream(ROOT + ".pio/transcript.txt", std::ios::binary) << text << "\n";
  check(false, "The console says something else than transcript.txt. The new text is in .pio/transcript.txt, compare it before you store it.");
}

void test_every_row_is_in_the_stored_session() {
  Lines lines;
  for (const Command& c : storedCommands()) {
    lines.push_back(c.line);
    lines.insert(lines.end(), c.during.begin(), c.during.end());
  }
  for (const Row& row : table()) {
    bool found = false;
    for (const std::string& line : lines) found = found || fits(row, line);
    check(found, std::string("no line for ") + row.name + " " + row.args);
  }
}

/// Digits without point and leading zeros: 0.500000 V is uv=500000.
std::string bare(const std::string& text) {
  std::string out;
  for (const char c : text) {
    if (c == '.' || (c == '0' && (out.empty() || !std::isalnum(static_cast<unsigned char>(out.back()))))) continue;
    out += c;
  }
  return out;
}
void test_a_program_gets_the_same_as_a_person() {
  std::vector<Command> commands = storedCommands();
  const auto notInRecords = [](const Command& c) { return has(c.line, "color") || has(c.line, "help"); };  // a program gets the list in another form
  commands.erase(std::remove_if(commands.begin(), commands.end(), notInRecords), commands.end());
  const auto session = [&](std::string (Bench::*form)(const std::string&, const Lines&)) {
    Bench b;  // one at a time, because the rows know only one console
    b.chip.alertAnswer = 0x91;
    Lines answers;
    for (const Command& c : commands) {
      answers.push_back((b.*form)(c.line, c.during));
      b.wait(TYPING_MS);
    }
    return answers;
  };
  const Lines texts = session(&Bench::say), answers = session(&Bench::ask);
  const Lines onlyForPrograms = {"boot", "seq", "req", "type", "cmd", "index", "rows", "protocol", "for", "last_ok_ms"};
  for (size_t i = 0; i < commands.size(); ++i) {
    const std::string digits = bare(texts[i]);
    for (const std::string& record : linesOf(answers[i])) {
      std::istringstream words(record.substr(0, record.rfind(" *")));
      for (std::string word; words >> word;) {
        const size_t equal = word.find('=');
        const std::string key = word.substr(0, equal);
        std::string data = word.substr(equal + 1);
        for (size_t at; (at = data.find("%20")) != std::string::npos;) data.replace(at, 3, " ");
        if (equal == std::string::npos || data == "-" || std::count(onlyForPrograms.begin(), onlyForPrograms.end(), key)) continue;
        check(has(texts[i], data) || has(digits, bare(data)), commands[i].line + ": people do not see " + word, texts[i] + answers[i]);
      }
    }
  }
}

// ---------------------------------------------------------------- documents
void test_the_readme_has_the_list_of_the_console() {
  const std::string text = load(ROOT + "README.md"), begin = "<!-- commands: help of the console -->\n```text\n";
  const size_t at = text.find(begin);
  check(at != std::string::npos, "README.md has no list of commands");
  const std::string stored = text.substr(at + begin.size(), text.find("```", at + begin.size()) - at - begin.size());
  std::string help = Bench().say("help");
  help = help.substr(help.find("[console]"));
  help.erase(help.find("[I] help"));
  if (stored == help) return;
  std::ofstream(ROOT + ".pio/help.txt", std::ios::binary) << help;
  check(false, "README.md has another list than the console. The right one is in .pio/help.txt.");
}

/// Every text in backticks that starts with a command, and every line behind "> " in a block. A name alone names the command.
void test_the_console_takes_the_commands_of_the_documents() {
  size_t found = 0;
  for (const char* name : {"README.md", "examples/README.md", "docs/IDF_PORT.md", "docs/ADS1115_HARDWARE_VALIDATION_PLAN.md"}) {
    bool isBlock = false, isList = false;
    for (const std::string& line : linesOf(load(ROOT + name))) {
      if (has(line, "<!-- commands")) isList = true;  // has its own test
      if (line.rfind("```", 0) == 0) {
        if (isBlock) isList = false;
        isBlock = !isBlock;
        continue;
      }
      Lines codes;
      if (isBlock) {
        if (!isList && line.rfind("> ", 0) == 0) codes.push_back(line.substr(2));
      } else {
        for (size_t at = 0; (at = line.find('`', at)) != std::string::npos;) {
          const size_t end = line.find('`', at + 1);
          if (end == std::string::npos) break;
          codes.push_back(line.substr(at + 1, end - at - 1));
          at = end + 1;
        }
      }
      for (const std::string& code : codes) {
        bool isCommand = isBlock, works = false;
        for (const Row& row : table()) {
          std::string_view rest = code;
          isCommand = isCommand || isName(row, testkit::detail::word(rest));
          works = works || fits(row, code) || (!isBlock && isName(row, code));
        }
        found += isCommand;
        check(!isCommand || works, std::string(name) + " has a line that the console does not take: " + code);
      }
    }
  }
  check(found > 20, "the documents name almost no command, so this test sees nothing");
}

// ---------------------------------------------------------------- errors and stops
/// A setup that no start would give, so that a lost setting shows up.
const Lines SETUPS[] = {{"gain 1", "rate 7", "diff 3", "comp mode window confirm", "comp th -300 700 confirm", "comp queue 4 confirm"},
                        {"rate 6", "comp latch 1 confirm", "comp pol high confirm", "comp rdy confirm", "mode cont"}};

struct Place {
  uint32_t transfer;  // since the start of the command
  bool chipHears;     // the write reached the chip, only the answer was lost
};
/// Runs the line on a new bench for each of its transfers.
template <class Test>
void atEveryTransfer(const Lines& before, const std::string& line, Test&& test) {
  uint32_t count = 0;
  {
    Bench b;
    b.say(before);
    const uint32_t from = b.bus.transfers;
    checkHas(b.say(line), ": OK (0)", line);
    count = b.bus.transfers - from;
  }
  check(count > 0, line + " does not use the bus");
  for (uint32_t i = 0; i < count; ++i) {
    for (const bool chipHears : {false, true}) {
      Bench b;
      b.say(before);
      test(b, Place{b.bus.transfers + i, chipHears});
    }
  }
}

void test_selftest_puts_everything_back_after_an_error() {
  for (const Lines& setup : SETUPS) {
    size_t red = 0;
    atEveryTransfer(setup, "selftest", [&](Bench& b, Place p) {
      const auto before = b.settings();
      b.bus.failFrom = p.transfer;
      b.bus.failures = 1;
      b.bus.chipHears = p.chipHears;
      const std::string text = b.say("selftest");
      const std::string where = "transfer " + std::to_string(p.transfer);
      // A driver that reads again, or an error while the old settings are written, may end well.
      check(has(text, "selftest: OK (0)") || has(text, "selftest: I2C_TIMEOUT (12), detail=263"), where + " hides its error", text);
      red += has(text, "I2C_TIMEOUT");
      check(b.settings() == before, where + " leaves other settings", text);
      check(value(text, "restored") == "yes" || has(text, "effect=none"), where + " does not say restored", text);
      checkHas(b.say("status"), "settings: VERIFIED", where);
    });
    check(red > 20, "too few errors");
  }
}

void test_selftest_says_when_it_cannot_put_the_settings_back() {
  Bench b;
  b.say(SETUPS[0]);
  b.bus.failFrom = b.bus.transfers + 12;
  b.bus.failures = 100000;
  const std::string text = b.say("selftest");
  checkHas(text, "I2C_TIMEOUT (12)");
  checkHas(text, "restored=no");
  checkHas(text, "cleanup=I2C_TIMEOUT");
  b.bus.failures = 0;
  checkHas(b.say("recover"), "verified=yes");
}

/// It would put other settings back than the ones it found.
void test_selftest_wants_known_settings() {
  for (const Lines& before : {Lines{"wreg 2 0x1234 confirm"}, Lines{"start 5"}, Lines{"busreset confirm"}, Lines{"invalidate"}}) {
    Bench b;
    b.say(before);
    b.wait(TYPING_MS);
    const auto settings = b.settings();
    const std::string text = b.say("selftest");
    checkHas(text, "effect=none, ", before[0]);
    checkHas(text, "use recover first", before[0]);
    check(b.settings() == settings, before[0]);
    checkHas(b.say(Lines{"recover", "selftest"}), "restored=yes", before[0]);
  }
}

void test_a_stop_at_any_time_puts_everything_back() {
  for (const Lines& setup : SETUPS) {
    atEveryTransfer(setup, "selftest", [&](Bench& b, Place p) {
      if (p.chipHears) return;
      const auto before = b.settings();
      b.bus.beforeTransfer = [&](uint32_t transfer) {
        if (transfer == p.transfer) b.port.rx = "cancel\n";
      };
      const std::string text = b.say("selftest");
      const std::string where = "stop at transfer " + std::to_string(p.transfer);
      check(b.settings() == before, where + " leaves other settings", text);
      check(value(text, "restored") == "yes" || has(text, "effect=none"), where, text);
      checkHas(text, "cancel: OK (0)", where);
      const std::string after = text.substr(text.find("cancel: OK"));
      check(count(after, "\n  ") <= 1, where + " goes on with the next check", text);
      checkHas(b.say("status"), "settings: VERIFIED", where);
    });
  }
}

void test_selftest_survives_a_restart_of_the_chip() {
  atEveryTransfer(SETUPS[0], "selftest", [&](Bench& b, Place p) {
    if (p.chipHears) return;
    const auto before = b.settings();
    b.bus.beforeTransfer = [&](uint32_t transfer) {
      if (transfer != p.transfer) return;
      const uint8_t reset = 0x06;
      (void)fakeWrite(0, &reset, 1, 1, &b.chip);  // the same as power off and on
    };
    const std::string text = b.say("selftest");
    check(b.settings() == before || has(text, "effect=none") || has(text, "restored=no"), "restart at transfer " + std::to_string(p.transfer), text);
  });
}

/// After an error in any command that writes the settings, the end says so and recover repairs it.
void test_a_failed_setting_is_told_and_recover_repairs_it() {
  for (const Row& row : table()) {
    const std::string line = sampleOf(row);
    if ((row.cls != testkit::Class::Setting && row.cls != testkit::Class::Load) || line == "selftest" || line == "invalidate" || line.rfind("own", 0) == 0) continue;
    atEveryTransfer({}, line, [&](Bench& b, Place p) {
      b.bus.failFrom = p.transfer;
      b.bus.failures = 1;
      b.bus.chipHears = p.chipHears;
      const std::string text = b.say(line), where = line + " with an error at transfer " + std::to_string(p.transfer);
      checkHas(text, "I2C_TIMEOUT (12), detail=263", where);
      if (p.chipHears && b.chip.writeCalls) check(value(text, "verified") != "yes", where, text);
      b.wait(TYPING_MS);  // the conversion of "start" ends
      std::string repaired = b.say("recover");
      if (line == "init") repaired = b.say(Lines{"own unbind", "init"});
      checkHas(repaired, ": OK (0)", where);
      checkHas(b.say("status"), "settings: VERIFIED", where);
    });
  }
}

/// Every operation of the owner style, moved by hand, with an error or a stop at each step.
void test_operations_by_hand_end_with_the_error_or_the_stop() {
  const Lines steps(12, "own poll 1");
  for (const std::string line : {"own init", "own apply", "own recover", "own shutdown", "own read 3"}) {
    Bench good;
    const std::string text = good.say(line, steps);
    checkHas(text, line.substr(0, line.find(' ', 4)) + ": OK (0)", line);
    for (uint32_t n = 0; n < 6; ++n) {
      Bench b;
      b.bus.failFrom = b.bus.transfers + n;
      b.bus.failures = 1;
      const std::string failed = b.say(line, Lines(200, "own poll 1"));
      check(!has(failed, "I2C_TIMEOUT") || has(failed, line.substr(0, line.find(' ', 4)) + ": I2C_TIMEOUT (12)"), line, failed);
      check(n || has(failed, "I2C_TIMEOUT"), line + " hides the first error", failed);
      check(count(failed, "own poll: I2C_TIMEOUT") <= 1, line + " tells an old error again", failed);

      Bench c;
      Lines during(n, "own poll 1");
      during.push_back("cancel");
      const std::string stopped = c.say(line, during);
      check(n > 1 || has(stopped, "CANCELLED (-)"), line, stopped);  // later it may have ended before
      checkHas(c.say("own"), "result_waits: no", line);
      checkHas(c.say("recover"), "verified=yes", line + stopped);
      checkHas(c.say("read"), "0.500000 V", line);
    }
  }
}

/// The driver leaves the operation of a call that waits open after some errors. Then every command said DRIVER_BUSY until a reset.
void test_one_lost_transfer_never_blocks_the_console() {
  const Lines starts[] = {{}, {"mode cont"}, {"comp queue 1 confirm", "invalidate"}, {"comp rdy confirm", "mode cont"}, {"wreg 1 0x0080 confirm"}, {"start 5"},
                          {"wreg 2 0x1234 confirm"}, {"busreset confirm"}, {"config write 0x4580 confirm"}};
  Lines lines = {"read", "read 3", "stress 3"};
  for (const Row& row : table()) {
    if (row.cls == testkit::Class::Setting || row.cls == testkit::Class::Load) lines.push_back(sampleOf(row));
  }
  size_t errors = 0;
  for (const Lines& start : starts) {
    for (const std::string& line : lines) {
      const Lines during(line.rfind("own", 0) ? 0 : 12, "own poll 3");
      uint32_t count = 0;
      {
        Bench b;
        b.say(start);
        const uint32_t from = b.bus.transfers;
        b.say(line, during);
        count = b.bus.transfers - from;
      }
      for (uint32_t i = 0; i < 4 * count; ++i) {
        Bench b;
        b.say(start);
        b.bus.failFrom = b.bus.transfers + i / 4;
        b.bus.failures = 1;
        b.bus.chipHears = i & 1;
        const std::string text = b.say(line, during);
        const std::string where = (start.empty() ? line : start.back() + ", " + line) + " with an error at transfer " + std::to_string(i / 4);
        errors += has(text, "[E]");
        check(!b.console.adc.jobActive() && !b.console.adc.terminalResultAvailable(), where + " leaves an operation open", text);
        b.wait(TYPING_MS);
        if (i & 2) checkHas(b.say("comp disable"), "comp disable: OK (0), detail=0, effect=changed, verified=yes", where);
        if (line == "own unbind" || line == "own bind") b.say("init");
        checkHas(b.say("recover"), "recover: OK (0)", where);
        b.chip.reg[0] = 8000;  // a reset has cleared it
        checkHas(b.say(Lines{"mode single", "init", "read"}), "0.500000 V", where);
      }
    }
  }
  check(errors > 1000, "too few errors");
}

/// The chip never says that it is idle, so the time of the call is over while its operation is open.
void test_a_chip_that_stays_busy_does_not_block_the_console() {
  for (const std::string line : {"read", "read 3", "gain 1", "shutdown", "init"}) {
    Bench b;
    b.say("mode cont");
    if (line[0] == 'r') b.say("mode single");
    b.chip.configReadOrMask = cmd::MASK_OS;
    b.chip.configReadXorMask = cmd::MASK_OS;
    checkHas(b.say(line), ": TIMEOUT (4)", line);
    b.chip.configReadOrMask = b.chip.configReadXorMask = 0;
    checkHas(b.say("recover"), "recover: OK (0)", line);
  }
}

void test_reading_goes_on_after_an_error() {
  for (const std::string line : {"read 5", "stress 5"}) {
    Bench b;
    b.bus.failFrom = b.bus.transfers + 4;
    b.bus.failures = 1;
    checkHas(b.say(line), ": I2C_TIMEOUT (12), detail=263, effect=none, ok=4, failed=1", line);
  }
  Bench b;
  b.bus.failFrom = b.bus.transfers + 4;
  b.bus.failures = 6;  // a loose wire, also the repair fails
  checkHas(b.say("read 20"), "ok=14, failed=6");
  checkHas(b.say("status"), "settings: VERIFIED");
  for (uint32_t second = 1; second < 14; ++second) {  // the start of a conversion is lost, then one transfer of the repair
    Bench c;
    const uint32_t from = c.bus.transfers;
    c.bus.beforeTransfer = [&](uint32_t transfer) {
      c.bus.failFrom = transfer;
      c.bus.failures = transfer == from || transfer == from + second;
    };
    checkHas(c.say("read 6"), "  6: 8000", "second error at transfer " + std::to_string(second));
  }
}

/// They wrote the last wanted settings after any error, and so they switched ALERT/RDY on again.
void test_reading_jobs_never_change_the_settings() {
  for (const Lines& before : {Lines{"comp queue 1 confirm", "wreg 1 0x4583 confirm"}, Lines{"comp rdy confirm", "busreset confirm"},
                              Lines{"comp queue 1 confirm", "wreg 2 0x1234 confirm"}, Lines{"mode cont"}, Lines{"start 5"}, Lines{"invalidate"}}) {
    for (const std::string line : {"read 3", "stress 3"}) {
      Bench b;
      b.say(before);
      b.wait(TYPING_MS);
      const auto settings = b.settings();
      const uint32_t writes = b.chip.writeCalls;
      const std::string text = b.say(line);
      check(b.settings() == settings && b.chip.writeCalls == writes, line + " writes after " + before.back(), text);
      checkHas(text, "ok=0, failed=1", line + " after " + before.back());
    }
  }
}

void test_reading_jobs_stop() {
  for (const std::string line : {"read 200", "stress 5000", "scan"}) {
    Bench b;
    const std::string text = b.say(line + "\ncancel");  // typed at once
    checkHas(text, "cancel: OK (0), detail=0, effect=none, stopped=" + line.substr(0, line.find(' ')), line);
    checkHas(text, "CANCELLED (-), detail=0, effect=none", line);
    checkHas(b.say("read"), "0.500000 V", line);
  }
}

// ---------------------------------------------------------------- a chip that is not there
void test_without_a_chip_every_command_ends_and_none_invents_a_value() {
  for (const Row& row : table()) {
    Bench b(-1, true);
    checkHas(b.startText, "[E] init: I2C_ERROR (3), detail=-1, effect=", row.name);
    const std::string line = sampleOf(row), text = b.say(line, {"cancel"});
    using testkit::Class;
    const bool needsBus = row.cls != Class::Cached && line != "invalidate" && line != "own bind" && line != "own unbind" && line != "busrecover confirm" && line.rfind("own init", 0) && line.rfind("own poll", 0);
    if (needsBus) check(has(text, "[E] "), line + " says nothing about the missing chip", text);
    for (const char* invented : {"raw: 0", "voltage: 0.0", "low: 0", "value: 0x"}) check(row.cls == Class::Cached || !has(text, invented), line, text);
  }
  Bench b(-1, true);
  checkHas(b.say("scan"), "scan: I2C_TIMEOUT (12)");
  b.bus.isDead = false;
  checkHas(b.say(Lines{"init", "read"}), "0.500000 V");
}

void test_a_stuck_bus_is_told_at_the_start() {
  Bench b(-1, false, testkit::I2cLines::SdaLow);
  checkHas(b.startText, "init: I2C_BUS (13), detail=0, effect=unknown, verified=no, SDA stays low");
  checkHas(b.say("busrecover confirm"), "I2C_BUS (13)");
  b.bus.lines = testkit::I2cLines::Free;
  checkHas(b.say(Lines{"busrecover confirm", "init"}), "init: OK (0)");
}

void test_a_restart_of_the_chip_is_visible_and_recover_repairs_it() {
  Bench b;
  b.say(SETUPS[0]);
  const auto before = b.settings();
  checkHas(b.say("busreset confirm"), "verified=yes");
  checkHas(b.say("config"), "input: AIN0-AIN1");
  checkHas(b.say("status"), "settings: UNKNOWN");
  checkHas(b.say("recover"), "verified=yes");
  check(b.settings() == before, "recover forgets settings");
}

// ---------------------------------------------------------------- old faults of the console
/// The regular work of the loop asks for the end of a conversion too. Its error was hidden, and "ready" said no for ever.
void test_an_error_of_the_regular_work_is_told() {
  Bench b;
  b.say("start");
  b.bus.failFrom = b.bus.transfers;
  b.bus.failures = 1;
  b.wait(TYPING_MS);
  checkHas(b.say("ready"), "ready: failed");
  checkHas(b.say("status"), "error of the regular work: I2C_TIMEOUT");
  checkHas(b.say(Lines{"recover", "start", "status"}), "error of the regular work: none");
}

/// BUSY alone is the word for a running command.
void test_a_running_conversion_is_not_called_a_running_command() {
  Bench b;
  checkHas(b.say(Lines{"rate 0", "start", "start"}), "start: DRIVER_BUSY (8)");
}

void test_a_raw_write_does_not_lead_to_a_wrong_voltage() {
  Bench b;
  checkHas(b.say("wreg 1 0x0B83 confirm"), "verified=yes");  // range 0.256 V, the driver remembers 2.048 V
  const std::string text = b.say(Lines{"read", "voltage"});
  check(!has(text, "voltage: 0"), "voltage with the wrong range", text);
  checkHas(b.say("config"), "range: 0.256000 V");
  checkHas(b.say(Lines{"recover", "gain 5", "own bind"}), "own bind: OK");
}

void test_own_read_uses_the_range_of_gain() {
  Bench b;
  b.say("gain 5");
  checkHas(b.say("own read 0", Lines(4, "own poll 3")), "voltage: 0.062500 V\n  input: AIN0\n  range: 0.256000 V");
  checkHas(b.say("config"), "gain: 5");
}

void test_comp_shows_only_what_the_chip_has() {
  Bench b;
  b.say(Lines{"comp rdy confirm", "wreg 3 0x7FFF confirm"});  // now 0 and 32767 are limits again
  checkHas(b.say("comp"), "comp_use: limits");
  checkHas(b.say("settings"), "comp_use: ready");
}

/// The write was acknowledged, but the chip has another value.
void test_a_wrong_read_back_is_told() {
  for (const char* line : {"wreg 2 0x1234 confirm", "config write 0x0583 confirm", "start 5", "gain 1", "busreset confirm", "init"}) {
    Bench b;
    b.chip.readXorMask[has(line, "wreg") ? 2 : 1] = 0x1000;
    const std::string text = b.say(line);
    checkHas(text, "READBACK_MISMATCH (16)", line);
    checkHas(text, "effect=changed, verified=no", line);
  }
  Bench unbound;
  unbound.say("own unbind");
  unbound.chip.readXorMask[1] = 0x1000;
  checkHas(unbound.say("comp disable"), "READBACK_MISMATCH (16)");
  Bench b;
  const uint32_t from = b.bus.transfers;
  b.bus.beforeTransfer = [&](uint32_t transfer) { b.chip.readXorMask[3] = transfer > from + 40 ? 1 : 0; };
  checkHas(b.say("selftest"), "restored=no");
}

void test_the_ranges_6_and_7_are_shown() {
  for (const char* line : {"wreg 1 0x0D83 confirm", "wreg 1 0x0F83 confirm", "config write 0x0F83 confirm"}) {
    Bench b;
    checkHas(b.say(line), "verified=yes");
    checkHas(b.say("config"), "gain: 5\n  range: 0.256000 V");
  }
}

void test_probe_and_config_change_nothing() {
  Bench b;
  b.say(SETUPS[1]);
  const auto before = b.settings();
  const uint32_t good = b.console.adc.totalSuccess(), writes = b.chip.writeCalls;
  checkHas(b.say("probe"), "identity: none");
  checkHas(b.say("probe 0x49"), "I2C_NACK_ADDR (10)");
  check(b.console.adc.totalSuccess() + b.console.adc.totalFailures() == good, "probe changes the counters of the driver");
  b.say("config");
  check(b.settings() == before && b.chip.writeCalls == writes, "config writes");
  checkHas(b.say("status"), "settings: VERIFIED");
}

/// addr only selects. It started the driver and lost a running job.
void test_addr_changes_only_the_next_init() {
  Bench b;
  const uint32_t before = b.bus.transfers;
  checkHas(b.say("addr 0x49"), "selected: 0x49\n  used: 0x48");
  check(b.bus.transfers == before, "addr uses the bus");
  checkHas(b.say("own read 0", {"addr 0x4A", "own poll 3", "own poll 3", "own poll 3"}), "own read: OK (0)");
  checkHas(b.say(Lines{"own bind", "addr"}), "selected: 0x4a\n  used: 0x4a");
}

/// Only the last word "confirm" lets ALERT/RDY switch something.
void test_the_comparator_output_asks_first() {
  for (const Row& row : table()) {
    if (!testkit::needsConfirm(row.cls)) continue;
    Bench b;
    const uint32_t before = b.bus.transfers;
    std::string line = sampleOf(row);
    line.erase(line.rfind(" confirm"));
    const std::string text = b.say(line);
    checkHas(text, "CONFIRM_MISSING", line);
    checkHas(text, "[W] would change: ", line);
    check(b.bus.transfers == before, line + " uses the bus without confirm");
  }
}

void test_comp_disable_never_asks_and_ends_a_job() {
  Bench b;
  b.say("comp queue 1 confirm");
  const std::string text = b.say("stress 5000", {"comp disable"});
  checkHas(text, "stopped by comp disable");
  checkHas(text, "comp disable: OK (0), detail=0, effect=changed, verified=yes");
  check((b.chip.reg[1] & 3) == 3, "ALERT/RDY is still on");
}

/// The runner ends a load with it. The driver refuses a setting while it is busy, not started or without a clock.
void test_comp_disable_works_in_every_state() {
  const std::string good = ": OK (0), detail=0, effect=changed, verified=yes", on = "comp queue 1 confirm";
  const auto isOff = [](const Bench& b) { return (b.chip.reg[1] & 3) == 3; };
  for (const Lines& before : {Lines{on}, Lines{"comp rdy confirm"}, Lines{"wreg 1 0x0080 confirm"}, Lines{"config write 0x4580 confirm"}, Lines{on, "invalidate"},
                              Lines{on, "rate 0", "start"}, Lines{on, "start 5"}, Lines{on, "mode cont"}, Lines{on, "mode cont", "start"}, Lines{on, "shutdown"},
                              Lines{on, "wreg 2 0x1234 confirm"}, Lines{on, "own unbind"}, Lines{"rate 7", "comp pol high confirm", on, "own unbind"}, Lines{"comp rdy confirm", "mode cont", "own unbind"}, Lines{on, "own bind"},
                              Lines{on, "addr 0x4B", "init"}, Lines{on, "addr 0x4B", "own bind", "probe 0x48"}}) {
    for (const char* line : {"comp disable", "comp queue disable"}) {
      Bench b;
      b.say(before);
      check(!isOff(b), before.back() + " does not leave ALERT/RDY on");
      const auto settings = b.settings();
      const bool converts = b.chip.modeledConversionActive;
      checkHas(b.say(line), good, line + (" after " + before.back()));
      check(b.chip.modeledConversionActive == converts || b.console.adc.isInitialized(), "it starts a conversion after " + before.back());
      check(isOff(b), "ALERT/RDY is still on after " + before.back());
      const bool isStarted = b.console.adc.isInitialized();
      check(isStarted || b.settings() == std::vector<uint16_t>{static_cast<uint16_t>(settings[0] | 3), settings[1], settings[2]}, "more than the queue is written after " + before.back());
      check(isStarted || !has(before.back(), "own bind") || has(b.say(Lines{"init", "read"}), "0.500000 V"), "init after " + before.back());
      check(isOff(b), "ALERT/RDY comes back after " + before.back());
    }
  }
  for (const size_t polls : {0, 1, 2, 5}) {
    for (const std::string line : {"own read 1", "own init", "own apply", "own recover", "own shutdown"}) {
      Bench b;
      b.say(on);
      Lines typed(polls, "own poll 1");
      typed.push_back("comp disable");
      std::string text = b.say(line, typed);
      if (!has(text, "comp disable:")) text = b.say("comp disable");  // the operation had ended before
      check(has(text, "comp disable" + good) && isOff(b), "ALERT/RDY is still on after " + line, text);
    }
  }
  Bench noClock;
  noClock.say("own bind");
  checkHas(noClock.say("own init", Lines(12, "own poll 3")), "own init: OK (0)");
  noClock.say("wreg 1 0x4580 confirm");
  checkHas(noClock.say("comp disable"), good, "without a clock");
  check(isOff(noClock), "ALERT/RDY is still on without a clock");
}

/// recover() is not the way to the off state: it writes the old settings first.
void test_comp_disable_never_switches_on() {
  for (const char* off : {"wreg 1 0x4583 confirm", "busreset confirm"}) {
    Bench b;
    b.say(Lines{"comp rdy confirm", off});
    check((b.chip.reg[1] & 3) == 3, std::string(off) + " leaves ALERT/RDY on");
    b.bus.beforeTransfer = [&](uint32_t) { check((b.chip.reg[1] & 3) == 3, std::string("comp disable switches ALERT/RDY on after ") + off); };
    checkHas(b.say(Lines{"comp disable", "recover"}), "recover: OK (0)", off);
    check((b.chip.reg[1] & 3) == 3, "recover brings it back");
  }
}

/// The start fails, but the chip is still on from before a reset of the ESP32.
void test_comp_disable_works_after_a_failed_start() {
  Bench b(-1, true, testkit::I2cLines::Free, 0x4A);
  b.chip.reg[1] = 0x8580;
  b.bus.isDead = false;
  checkHas(b.say("comp disable"), "addr: 0x4a");
  check(b.chip.reg[1] == 0x8583, "ALERT/RDY is still on");

  b.chip.expectedAddress = 0x4B;  // another board, the chip is found by hand
  b.say(Lines{"addr 0x4B", "init", "comp queue 1 confirm", "addr 0x49", "own unbind"});
  checkHas(b.say("comp disable"), "addr: 0x4b");
  check((b.chip.reg[1] & 3) == 3, "ALERT/RDY is still on at the other address");
}

/// A chip at another address could only be used by hand, so the test runner could not start.
void test_the_board_chooses_the_address_of_the_start() {
  Bench b(-1, false, testkit::I2cLines::Free, 0x49);
  checkHas(b.startText, "init: OK (0)");
  checkHas(b.say("addr"), "selected: 0x49\n  used: 0x49");
  checkHas(b.say("read"), "0.500000 V");
}

/// "comp th" refused the limits of the ready pin, so a program could not put them back.
void test_every_shown_setting_can_be_written_again() {
  Bench b;
  b.say("comp rdy confirm");
  const auto before = b.settings();
  b.say(Lines{"comp th -1000 1000 confirm", "comp disable"});
  checkHas(b.say("comp th 0 -32768 confirm"), "verified=yes");
  check(b.settings() == before, "the ready pin is not back");
}

void test_the_ready_pin_ends_the_wait() {
  Bench b(4);
  checkHas(b.say("comp rdy confirm"), "verified=yes");
  checkHas(b.say("settings"), "ready_mode: yes\n  ready_by_pin: yes");
  checkHas(b.say("read"), "0.500000 V");
  checkHas(b.say("selftest"), "selftest: OK (0)");
  checkHas(b.say("comp"), "comp_use: ready");
}

void test_the_bus_adapter_tells_every_cause() {
  using testkit::I2cCause;
  const struct {
    I2cCause cause;
    bool sent;
    Err expected;
  } CASES[] = {{I2cCause::Ok, true, Err::OK},          {I2cCause::Nack, true, Err::I2C_NACK_ADDR},     {I2cCause::Timeout, true, Err::I2C_TIMEOUT},
               {I2cCause::Error, true, Err::I2C_ERROR}, {I2cCause::Timeout, false, Err::I2C_TIMEOUT}, {I2cCause::Error, false, Err::INVALID_PARAM}};
  for (const auto& c : CASES) {
    testkit::I2cResult r;
    r.cause = c.cause;
    r.sent = c.sent;
    r.raw = 77;
    const Status s = ads1115_bus::answer(r);
    TEST_ASSERT_EQUAL_UINT8(static_cast<uint8_t>(c.expected), static_cast<uint8_t>(s.code));
    TEST_ASSERT_EQUAL_INT32(s.ok() ? 0 : 77, s.detail);
  }
}

}  // namespace

int main() {
  UNITY_BEGIN();
  RUN_TEST(test_the_session_is_as_stored);
  RUN_TEST(test_every_row_is_in_the_stored_session);
  RUN_TEST(test_a_program_gets_the_same_as_a_person);
  RUN_TEST(test_the_readme_has_the_list_of_the_console);
  RUN_TEST(test_the_console_takes_the_commands_of_the_documents);
  RUN_TEST(test_selftest_puts_everything_back_after_an_error);
  RUN_TEST(test_selftest_says_when_it_cannot_put_the_settings_back);
  RUN_TEST(test_selftest_wants_known_settings);
  RUN_TEST(test_a_stop_at_any_time_puts_everything_back);
  RUN_TEST(test_selftest_survives_a_restart_of_the_chip);
  RUN_TEST(test_a_failed_setting_is_told_and_recover_repairs_it);
  RUN_TEST(test_operations_by_hand_end_with_the_error_or_the_stop);
  RUN_TEST(test_one_lost_transfer_never_blocks_the_console);
  RUN_TEST(test_a_chip_that_stays_busy_does_not_block_the_console);
  RUN_TEST(test_reading_goes_on_after_an_error);
  RUN_TEST(test_reading_jobs_never_change_the_settings);
  RUN_TEST(test_reading_jobs_stop);
  RUN_TEST(test_without_a_chip_every_command_ends_and_none_invents_a_value);
  RUN_TEST(test_a_stuck_bus_is_told_at_the_start);
  RUN_TEST(test_a_restart_of_the_chip_is_visible_and_recover_repairs_it);
  RUN_TEST(test_an_error_of_the_regular_work_is_told);
  RUN_TEST(test_a_running_conversion_is_not_called_a_running_command);
  RUN_TEST(test_a_raw_write_does_not_lead_to_a_wrong_voltage);
  RUN_TEST(test_own_read_uses_the_range_of_gain);
  RUN_TEST(test_comp_shows_only_what_the_chip_has);
  RUN_TEST(test_a_wrong_read_back_is_told);
  RUN_TEST(test_the_ranges_6_and_7_are_shown);
  RUN_TEST(test_probe_and_config_change_nothing);
  RUN_TEST(test_addr_changes_only_the_next_init);
  RUN_TEST(test_the_comparator_output_asks_first);
  RUN_TEST(test_comp_disable_never_asks_and_ends_a_job);
  RUN_TEST(test_comp_disable_works_in_every_state);
  RUN_TEST(test_comp_disable_never_switches_on);
  RUN_TEST(test_comp_disable_works_after_a_failed_start);
  RUN_TEST(test_the_board_chooses_the_address_of_the_start);
  RUN_TEST(test_every_shown_setting_can_be_written_again);
  RUN_TEST(test_the_ready_pin_ends_the_wait);
  RUN_TEST(test_the_bus_adapter_tells_every_cause);
  return UNITY_END();
}

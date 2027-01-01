"""Runs the whole plan of tools/run_ads1115_hil.py against the shipped console with a model of the chip, first a good one, then with one fault each.
No fault may end with PASS. Needs g++ (or CXX). Usage: python test/hil/run.py [part of a name ...], or --program FILE to build only the good program."""
import json
import os
import shutil
import subprocess
import sys
import tempfile
from concurrent.futures import ThreadPoolExecutor
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BENCH = ROOT / "docs/hil/bench.example.json"
CONSOLE, MODEL, BOARD, PROGRAM = "examples/common/Ads1115Console.cpp", "test/FakeAds1115.h", "test/test_console/ModelBoard.h", "test/hil/program.cpp"
SOURCES = ("src/ADS1115.cpp", "examples/common/testkit/testkit_console.cpp", CONSOLE, PROGRAM)
COMMIT = "0123456789abcdef0123456789abcdef01234567"         # of program.cpp
LIE = "c.effect(Effect::Changed); c.verified(true); return {};"

# name, file, old text, new text, the cause that must be found. "" means that the run must be good
FAULTS = [
    ("the good program", PROGRAM, "", "", ""),
    ("other settings at the start", PROGRAM, "  port.run(", """  (void)console.adc.setMux(Mux::AIN2_GND);
  (void)console.adc.setGain(Gain::FSR_4_096V);
  (void)console.adc.setDataRate(DataRate::SPS_250);
  (void)console.adc.setComparatorPolarity(ComparatorPolarity::ACTIVE_HIGH);
  (void)console.adc.enableConversionReadyPin();
  port.run(""", ""),
    ("the chip at 0x49", PROGRAM, "ADDRESS = 0x48;", "ADDRESS = 0x49;", ""),
    ("four chips", BOARD, "address == chip_.expectedAddress ?", "address >= 0x48 && address <= 0x4B ?", ""),
    # the console says something that is not true
    ("comp disable leaves it on", CONSOLE, "Result comparatorOff(Call& c) {", "Result comparatorOff(Call& c) { " + LIE, "readback"),
    ("comp disable refused while a conversion runs", CONSOLE, "if (s.code == Err::BUSY) {", "if (false) {", "code"),
    ("gain is not written", CONSOLE, "Result setGain(Call& c) {", "Result setGain(Call& c) { " + LIE, "readback"),
    ("recover writes nothing", CONSOLE, "Result recover(Call& c) {", "Result recover(Call& c) { " + LIE, "readback"),
    ("invalidate does nothing", CONSOLE, "return answer(adc().invalidateDeviceState());", "return {};", "readback"),
    ("selftest does not put back", CONSOLE, "const Status back = restore(before.profile);", "const Status back;", "restore"),
    ("voltage with a fixed range", CONSOLE, "rawToMicrovolts(code, adc().getGain(), microvolts)", "rawToMicrovolts(code, ads::Gain::FSR_2_048V, microvolts)", "value"),
    ("read without a voltage", CONSOLE, 'c.value("raw", r, code);\n  c.value("uv", r, microvolts, named("voltage", 6, "V"));', 'c.value("raw", r, code);\n  (void)microvolts;', "value"),
    ("stress reads one less", CONSOLE, "for (uint32_t i = 0; i < count && goOn(c); ++i) {", "for (uint32_t i = 1; i < count && goOn(c); ++i) {", "value"),
    ("stress does not stop", CONSOLE, "i < count && goOn(c); ++i) {", "i < count && (goOn(c), true); ++i) {", "no_done"),
    ("no comp disable without a chip", CONSOLE, "if (!adc().isInitialized()) {\n    c.hexValue(", "if (false) {\n    c.hexValue(", "code"),
    # the chip or the bus does something wrong
    ("other input", PROGRAM, ": mux - 4]", ": 0]", "value"),
    ("the range of 0.256 V has a wrong scale", PROGRAM, "gainFullScaleMicrovolts(static_cast<Gain>(gain))", "(gain == 5 ? 282000 : gainFullScaleMicrovolts(static_cast<Gain>(gain)))", "value"),
    ("old input after a change", MODEL, "bus.modeledConfig = value;", "", "value"),
    ("limits are not written", MODEL, "    bus->reg[bus->lastWriteReg] = bus->lastWriteValue;",
     "    if (bus->lastWriteReg != cmd::REG_HI_THRESH) bus->reg[bus->lastWriteReg] = bus->lastWriteValue;", "code"),
    ("no answer to the alert address", PROGRAM, "if (isOn && holds &&", "if (false &&", "code"),
    ("no reset by the general call", MODEL, "if (bus->writeStatus.ok() || bus->applyFailedWrite) {", "if (false) {", "code"),
    ("a second device", BOARD, "address == chip_.expectedAddress ?", "address == chip_.expectedAddress || address == 0x49 ?", "value"),
    ("the chip starts again", PROGRAM, "chip.nowMs = port.now(); }", """chip.nowMs = port.now();
    static int fast = 0;
    if (chip.reg[2] != 0xfc18 || (chip.reg[1] & 0xe0) != 0xe0 || ++fast != 100) return;
    chip.reg[1] = 0x8583, chip.reg[2] = 0x8000, chip.reg[3] = 0x7fff; }""", "readback"),
    ("the chip starts again between two reads", MODEL, "    bus->alertAnswer = 0;", """    bus->alertAnswer = 0;
    static int reads = 0;
    reads = bus->lastWriteReg == 1 && (bus->reg[1] & 0xe0) == 0x80 ? reads + 1 : 0;
    if (reads == 200) bus->reg[1] = 0x8583, bus->reg[2] = 0x8000, bus->reg[3] = 0x7fff;""", "readback"),
    ("a transfer takes 6 s", PROGRAM, "chip.nowMs = port.now(); }",
     "if (bus.transfers == 600) std::this_thread::sleep_for(std::chrono::seconds(6)); chip.nowMs = port.now(); }", "no_done"),
    # the ESP32 or the line does something wrong
    ("the ESP32 starts again", PROGRAM, "port.run([&] { console.poll(); });", """while (bus.transfers < 900) console.poll();
  Ads1115Console second({port, bus, "0123456789abcdef0123456789abcdef01234567", "clean", -1, nullptr, ADDRESS});
  second.start();
  port.run([&] { second.poll(); });""", "restart"),
    ("a byte is lost", PROGRAM, "testkit::ProgramPort port;", """struct : testkit::ProgramPort {
    size_t write(const char* data, size_t size) override {
      const bool loses = sent < 90000 && (sent += size) >= 90000;
      return ProgramPort::write(data, size - loses) + loses;
    }
    size_t sent = 0;
  } port;""", "stream"),
]
OTHER_CHIPS = [{"addr": a, "name": "another ADS1115", "general_call_ok": True} for a in ("0x49", "0x4a", "0x4b")]
BENCHES = {"the chip at 0x49": dict(probe=dict(addr="0x49")), "four chips": dict(other_devices=OTHER_CHIPS)}     # what differs from the example


def compiler(*args, cwd=ROOT):
    subprocess.run([os.environ.get("CXX", "g++"), *map(str, args)], cwd=cwd, check=True)


def compile_one(tree, source, out):
    compiler("-std=c++17", "-O1", "-Iinclude", "-Iexamples", "-c", source, "-o", out, cwd=tree)


def build(work, fault):
    """The program in its own folder. Only the source that has the fault is compiled again."""
    name, file, old, new, _ = fault
    folder, changed = work / name.replace(" ", "_"), CONSOLE if file == CONSOLE else PROGRAM
    folder.mkdir()
    if old:
        for part in ("include", "src", "examples/common", "test"):
            shutil.copytree(ROOT / part, folder / part)
        text = (folder / file).read_text(encoding="utf-8")
        if text.count(old) != 1:
            sys.exit(f"{name}: {file} has the old text {text.count(old)} times")
        (folder / file).write_text(text.replace(old, new), encoding="utf-8")
        compile_one(folder, changed, folder / f"{Path(changed).stem}.o")
    objects = [(folder if old and source == changed else work) / f"{Path(source).stem}.o" for source in SOURCES]
    compiler(*objects, "-static" if os.name == "nt" else "-pthread", "-o", folder / "console.exe")
    return folder


def run(folder, changes):
    """The result of the whole plan. Each run has its own home, because the claim of the board lies there."""
    home, bench = folder / "home", folder / "bench.json"
    home.mkdir()
    bench.write_text(json.dumps({**json.loads(BENCH.read_text(encoding="utf-8")), **changes}), encoding="utf-8")
    done = subprocess.run(
        [sys.executable, "-B", ROOT / "tools/run_ads1115_hil.py", "--bench", bench, "--framework", "arduino", "--expect-commit", COMMIT,
         "--full", "--soak-cycles", "2", "--out", folder / "out", "--program", folder / "console.exe"],
        env={**os.environ, "HOME": str(home), "USERPROFILE": str(home)}, capture_output=True, text=True, encoding="utf-8", errors="replace")
    results = list((folder / "out").glob("*/result.json"))
    return done, json.loads(results[0].read_text(encoding="utf-8")) if results else {}


def is_right(cause, done, result):
    if cause:
        return result.get("verdict") in ("FAIL", "INCONCLUSIVE") and cause in result["causes"]
    unsent = [x["name"] for x in result.get("not_tested", []) if x["name"].startswith(("command ", "case "))]
    return done.returncode == 0 and (result.get("verdict"), result["restore"]["result"], unsent) == ("PASS", "equal", ["command color <on|off>"])


def main(args):
    with tempfile.TemporaryDirectory() as name, ThreadPoolExecutor(4) as compilers, ThreadPoolExecutor(8) as runs:
        work = Path(name)
        list(compilers.map(lambda source: compile_one(ROOT, source, work / f"{Path(source).stem}.o"), SOURCES))
        if args[:1] == ["--program"]:
            shutil.copy(build(work, FAULTS[0]) / "console.exe", args[1])
            return 0
        wanted = [fault for fault in FAULTS if not args or any(part in fault[0] for part in args)]
        folders = list(compilers.map(lambda fault: build(work, fault), wanted))
        bad = 0
        for fault, (done, result) in zip(wanted, runs.map(run, folders, [BENCHES.get(fault[0], {}) for fault in wanted])):
            right = is_right(fault[4], done, result)
            bad += not right
            print(f"{'good' if right else 'BAD '} {fault[0]}: {result.get('verdict')} {' '.join(result.get('causes', []))}", flush=True)
            if not right:
                print(f"wanted: {fault[4] or 'PASS'}\n{done.stdout[-3000:]}{done.stderr[-3000:]}")
        if not args:        # 7 days, the longest soak that the runner offers
            plan = [sys.executable, "-B", ROOT / "tools/run_ads1115_hil.py", "--bench", BENCH, "--dry-run", "--full", "--soak-seconds", "604800"]
            done = subprocess.run(plan, capture_output=True, text=True, encoding="utf-8", errors="replace")
            bad += done.returncode != 0
            print(f"{'BAD ' if done.returncode else 'good'} a soak of 7 days can be planned{done.stderr[-1000:] if done.returncode else ''}")
    print(f"{len(wanted)} runs, {bad} bad")
    return bool(bad)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))

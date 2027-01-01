"""Tests an ADS1115 on a board over its console. Usage: python tools/run_ads1115_hil.py --help

The board runs examples/01_basic_bringup_cli or examples/esp_idf/basic. docs/ADS1115_HARDWARE_VALIDATION_PLAN.md says
what to wire and how to start.
"""
import sys

from testkit import BASE, main, row

INPUTS = ["AIN0-AIN1", "AIN0-AIN3", "AIN1-AIN3", "AIN2-AIN3", "AIN0", "AIN1", "AIN2", "AIN3"]
SET_MUX = {str(n): f"diff {n}" if n < 4 else f"ch {n - 4}" for n in range(8)}
RANGES_UV = [6144000, 4096000, 2048000, 1024000, 512000, 256000]
SPEEDS = [8, 16, 32, 64, 128, 250, 475, 860]

COMP_OFF = dict(comp_mode="trad", comp_pol="low", comp_latch="0", comp_queue="disable")
OF_INIT = dict(mux="4", gain="2", rate="4", mode="single", **COMP_OFF, low="-32768", high="32767")
OF_CHIP = {**OF_INIT, "mux": "0"}                   # after a general call reset
READY_PIN = dict(comp_mode="trad", comp_latch="0", comp_queue="1", low="0", high="-32768")
OTHER = dict(mux="5", gain="1", rate="4", mode="single", **COMP_OFF, low="-1000", high="1000")      # what SET_OTHER sets


# ---------------------------------------------------------------- steps
def ask(command, code="OK", effect="none", more=None, **fields):
    return dict(command=command, expect=dict(code=code, effect=effect, fields=fields), **more or {})


def put(command, **after):
    """A command that changes the chip, and the settings that must then differ."""
    return dict(command=command, expect=dict(effect="changed"), after=after)


def refused(code, *commands):
    return [ask(command, code) for command in commands]


def by_hand(command, *polls, end=None, beside=()):
    """An operation that only "own poll" moves on. polls: (transfers, effect), without a transfer the driver waits for the conversion.
    beside: steps after the first poll."""
    steps = [ask("own poll 3", effect=effect, transfers=str(n), more=dict(wait_ms=0 if n else 50)) for n, effect in polls]
    return [dict(command=command, job="steps"), *steps[:1], *beside, *steps[1:], end or dict(command=None, expect=dict(effect="changed"))]


SET_OTHER = [put("config write 0x5383 confirm", mux="5", gain="1", rate="4", mode="single", **COMP_OFF, config_state="UNKNOWN"),
             put("comp th -1000 1000 confirm", low="-1000", high="1000", config_state="VERIFIED")]
# The limits show a restart of the chip. The off command is there because "comp th" counts as a load
START_CYCLE = [put("init", **OF_INIT), put("comp th -1000 1000 confirm", low="-1000", high="1000"), put("comp disable", comp_queue="disable")]
CONVERT = [ask("start"), dict(command="ready", until=dict(ready="yes"), tries=20, wait_ms=50)]
# for cases after which the driver does not know the chip until recover
DRIVER = dict(state=["status"], own=["config_state"], free=["state", "dirty", "conversion", "service_error"])
OWN = ["bound", "initialized", "config_state", "generation", "operation", "operation_state", "step", "last_status", "token", "result_waits"]
READY = ask("status", state="READY", config_state="VERIFIED", dirty="no", service_error="none")


# ---------------------------------------------------------------- the plan
def plan(bench):
    address, ranges, others = bench["probe"]["addr"], bench.get("ranges", {}), [x["addr"] for x in bench["other_devices"]]
    everybody = sorted([address, *others])
    empty = next((a for a in ("0x4b", "0x4a", "0x49", "0x48") if a not in everybody), None)

    def voltage(answer, saved):
        """Raw code and voltage belong together, and the voltage is in the range of its input, as far as the chip can show it."""
        at = {**saved.get("at", {}), **answer}
        full, pins = int(at["range_uv"]), at["input"].split("-")
        codes = [int(value) for name, value in answer.items() if name.split(".")[0] == "raw"]
        volts = [int(value) for name, value in answer.items() if name.split(".")[0] in ("uv", "min_uv", "max_uv")]
        if any(abs(code * full / 32768 - uv) > 1 for code, uv in zip(codes, volts)):
            return f"codes {codes} are not {volts} uV in a range of {full} uV"
        low, high = ranges.get(f"{pins[0].lower()}_uv", [-full, full])
        if len(pins) == 2:
            low_2, high_2 = ranges.get(f"{pins[1].lower()}_uv", [-full, full])
            low, high = low - high_2, high - low_2
        shown = [min(max(uv, -full), full * 32767 // 32768) for uv in (low, high)]
        return None if volts and all(shown[0] - 1 <= uv <= shown[1] + 1 for uv in volts) else f"{at['input']} has {volts} uV, {shown} wanted"

    def code(answer, saved):
        """The same for a raw code alone."""
        return voltage({**answer, "uv": round(int(answer["raw"]) * int(saved["at"]["range_uv"]) / 32768)}, saved)

    def stress(count, limit_ms, **more):
        return dict(command=f"stress {count}", job=True, limit_ms=limit_ms, expect=dict(fields=dict(ok=str(count), failed="0")), judge=voltage, **more)

    read = ask("read", raw=[-32768, 32767], more=dict(judge=voltage, save="at"))
    not_tested = [("color", "only changes the text for people"),
                  ("ALERT/RDY pin", "its level needs a meter, a scope or a wire to the ESP32"),
                  ("short loss of the supply", "outside of the soak cases it is only seen while the limits are not those after power on"),
                  ("speed of the conversions", "needs a time base that is better than the console")]
    not_tested += [(f"voltage at AIN{n}", "no range in the bench file") for n in range(4) if f"ain{n}_uv" not in ranges]
    if ranges.get("ain0_uv", [0, 6144000])[1] > 250000:
        not_tested.append(("scale of the range 0.256 V", "AIN0 is not below 0.25 V, so only the end of this range is seen"))
    if not empty:
        not_tested.append(("start without a chip", "all four addresses are in use"))
    return dict(
        library="ADS1115", chip="ADS1115", start_writes="config,thresholds",
        commands=BASE + [
            row("read", "-", "read"),
            row("read", "<count:1..10000>", "read"),
            row("start", "-", "read"),
            row("start", "<mux:0..7>", "setting"),
            row("ready", "-", "read"),
            row("raw", "-", "read"),
            row("latest", "-", "read"),
            row("voltage", "-", "read"),
            row("init", "-", "setting"),
            row("config", "-", "read"),
            row("settings"),
            row("timing"),
            row("ch", "<ain:0..3>", "setting"),
            row("diff", "<pair:0..3>", "setting"),
            row("gain", "<0..5>", "setting"),
            row("rate", "<0..7>", "setting"),
            row("mode", "<single|cont>", "setting"),
            row("shutdown", "-", "setting"),
            row("recover", "-", "setting"),
            row("invalidate", "-", "setting"),
            row("health"),
            row("comp", "-", "read"),
            row("comp disable", "-", "setting"),
            row("comp queue", "disable", "setting"),
            row("comp queue", "<1|2|4>", "load"),
            row("comp th", "<low:-32768..32767> <high:-32768..32767>", "load"),
            row("comp mode", "<trad|window>", "load"),
            row("comp pol", "<low|high>", "load"),
            row("comp latch", "<0..1>", "load"),
            row("comp rdy", "-", "load"),
            row("reg", "<reg:0..3>", "read"),
            row("wreg", "<reg:1..3> <value:0..65535>", "load"),
            row("config write", "<value:0..65535>", "load"),
            row("scan", "-", "read"),
            row("probe", "<addr:0x08..0x77>", "read"),
            row("addr"),
            row("addr", "<addr:0x48..0x4B>"),
            row("alert", "-", "bus"),
            row("busreset", "-", "bus"),
            row("busrecover", "-", "bus"),
            row("own"),
            row("own bind", "-", "setting"),
            row("own init", "-", "setting"),
            row("own apply", "-", "setting"),
            row("own recover", "-", "setting"),
            row("own shutdown", "-", "setting"),
            row("own read", "<ain:0..3>", "setting"),
            row("own poll", "<transfers:0..255>", "setting"),
            row("own unbind", "-", "setting"),
            row("stress", "<count:1..100000>", "read"),
            row("selftest", "-", "setting"),
        ],
        config=dict(
            read=["config"],
            free=["input", "range_uv", "sps", "comp_use"],                  # say the same as mux, gain, rate, low, high and comp_queue
            set=dict(
                addr="addr {addr}", used="init", clock="init", config_state="recover",      # only in cases with the state addr, own or status
                mux=SET_MUX, gain="gain {gain}", rate="rate {rate}", mode="mode {mode}",
                low="comp th {low} {high} confirm", high="comp th {low} {high} confirm",
                comp_mode="comp mode {comp_mode} confirm", comp_pol="comp pol {comp_pol} confirm", comp_latch="comp latch {comp_latch} confirm",
                comp_queue={"disable": "comp disable", **{n: f"comp queue {n} confirm" for n in "124"}})),     # last, it switches ALERT/RDY on
        cases=[
            # ------------------------------------------------ only looks
            dict(id="start", kind="check", steps=[
                ask("status", state="READY", config_state="VERIFIED", dirty="no", service_error="none", job="none"),
                ask("addr", addr=address, used=address), ask(f"addr {address}", addr=address, used=address),
                dict(command="config", save="start"),
                dict(command="settings", same="start", free=["ready_mode", "ready_by_pin", "alert_level"]),
                dict(command="comp", same="start", free=["mux", "input", "gain", "range_uv", "rate", "sps", "mode"]),
                ask("own", bound="yes", initialized="yes", config_state="VERIFIED", operation="none", result_waits="no"),
                ask("health", online="yes", failures="0"),
                dict(command="help comp th", expect=dict(fields={"class": "load"})),
                ask("cancel", stopped="none")]),
            dict(id="bus", kind="check", steps=[
                ask("health", more=dict(save="health")),
                dict(command="scan", job=True, limit_ms=60000, expect=dict(fields=dict(
                    found=str(len(everybody)), **{f"addr.{i}" if others else "addr": a for i, a in enumerate(everybody)}))),
                ask("probe", addr=address, identity="none"),
                ask(f"probe {address}", addr=address),
                *([ask(f"probe {empty}", "I2C_NACK_ADDR")] if empty else []),
                dict(command="health", same="health")]),                    # none of them counts
            dict(id="read", kind="check", steps=[
                read,
                dict(command="read 3", job=True, expect=dict(fields=dict(ok="3", failed="0")), judge=voltage),
                *CONVERT, dict(command="raw", judge=code),
                *CONVERT, dict(command="voltage", judge=voltage, save="last"),
                dict(command="latest", same="last", free=["uv"]),
                dict(command="reg 0", judge=lambda answer, saved: None if int(answer["value"], 16) == int(saved["last"]["raw"]) & 0xFFFF else "another code than voltage")]),
            # ------------------------------------------------ each setting
            dict(id="input", kind="write", field="mux", test_values=["3", "7"], during=[
                step for n in range(8) for step in (put(SET_MUX[str(n)], mux=str(n)), ask("read", input=INPUTS[n], more=dict(judge=voltage)))]),
            dict(id="gain", kind="write", field="gain", test_values=["0", "5"], during=[put("ch 0", mux="4")] + [      # AIN0 is inside of every range
                step for n in range(6) for step in (put(f"gain {n}", gain=str(n)), ask("read", range_uv=str(RANGES_UV[n]), more=dict(judge=voltage)))]),
            dict(id="rate", kind="write", field="rate", test_values=["7", "0"], during=[
                step for n, speed in enumerate(SPEEDS) for step in (
                    put(f"rate {n}", rate=str(n)), ask("settings", sps=str(speed)), ask("timing", worst_us=[1000000 // speed, 1200000 // speed + 1000]), read,
                    stress(8, 5000))]),
            dict(id="mode", kind="write", field="mode", test_values=["cont", "single"], during=[
                put("mode single", mode="single"), read,
                put("mode cont", mode="cont"), *CONVERT[1:], dict(command="raw", judge=code), dict(command="latest", judge=code),
                ask("read", "UNSUPPORTED_OPERATION"), ask("voltage", "UNSUPPORTED_OPERATION")]),
            dict(id="limits", kind="check", steps=[
                put("comp th -1000 1000 confirm", low="-1000", high="1000"), ask("reg 2", value="0xfc18"), ask("reg 3", value="0x03e8"),
                put("comp th 100 20000 confirm", low="100", high="20000"), ask("reg 2", value="0x0064"), ask("reg 3", value="0x4e20")]),
            dict(id="comp_mode", kind="write", field="comp_mode", test_values=["window", "trad"]),
            dict(id="comp_pol", kind="write", field="comp_pol", test_values=["high", "low"]),
            dict(id="comp_latch", kind="write", field="comp_latch", test_values=["1", "0"]),
            dict(id="comp_queue", kind="write", field="comp_queue", test_values=["2", "4"], during=[
                put("comp queue 1 confirm", comp_queue="1"), ask("comp", comp_queue="1"), put("comp queue disable", comp_queue="disable"),
                put("rate 0", rate="0"), put("comp queue 4 confirm", comp_queue="4"), ask("start"),
                put("comp disable", comp_queue="disable"), ask("comp", comp_use="off")]),       # also while a conversion runs
            dict(id="ready_pin", kind="check", steps=[
                put("comp rdy confirm", **READY_PIN), ask("comp", comp_use="ready"), ask("settings", ready_mode="yes", more=dict(save="at")),
                *CONVERT, dict(command="raw", judge=code),
                put("comp th -1000 1000 confirm", low="-1000", high="1000"), put("comp th 0 -32768 confirm", low="0", high="-32768")]),
            # ------------------------------------------------ comparator and SMBus alert, needs no wire at ALERT/RDY
            dict(id="alert", kind="check", steps=[
                put("gain 0", gain="0"), put("comp latch 1 confirm", comp_latch="1"),
                put("comp mode trad confirm", comp_mode="trad"), put("comp th -32768 -32767 confirm", low="-32768", high="-32767"),
                put("comp queue 1 confirm", comp_queue="1"), ask("comp", comp_use="limits"),
                *CONVERT, ask("alert confirm", effect="changed", addr=address), ask("alert confirm", "I2C_ERROR"),
                put("comp mode window confirm", comp_mode="window"),        # the chip only tells the side in this mode (SBAS444E 7.3.9)
                *CONVERT, ask("alert confirm", effect="changed", addr=address, side="high"), ask("alert confirm", "I2C_ERROR"),
                put("comp th 32766 32767 confirm", low="32766", high="32767"),
                *CONVERT, ask("alert confirm", effect="changed", addr=address, side="low"), ask("alert confirm", "I2C_ERROR")]),
            # ------------------------------------------------ registers, start and stop
            dict(id="registers", kind="check", **DRIVER, steps=[
                *SET_OTHER, ask("reg 1", value="0xd383"), READY,
                put("wreg 1 0x47a3 confirm", mux="4", gain="3", rate="5", config_state="UNKNOWN"), ask("read", "DRIVER_BUSY"),
                put("recover", **OTHER, config_state="VERIFIED"),
                put("wreg 2 0x8123 confirm", low="-32477", config_state="UNKNOWN"), put("recover", **OTHER, config_state="VERIFIED"),
                put("wreg 3 0x7123 confirm", high="28963", config_state="UNKNOWN"), put("recover", **OTHER, config_state="VERIFIED"),
                put("wreg 1 0x0080 confirm", mux="0", gain="0", mode="cont", comp_queue="1", config_state="UNKNOWN"),
                put("comp disable", **OTHER, config_state="VERIFIED"), READY]),
            dict(id="start_at", kind="check", **DRIVER, steps=[
                put("ch 2", mux="6"), put("start 5", mux="5", config_state="UNKNOWN"), dict(command="config", save="at"), *CONVERT[1:], dict(command="raw", judge=code),
                ask("read", "CONFIG_UNKNOWN"), put("recover", mux="6", config_state="VERIFIED"), read]),
            dict(id="init", kind="check", steps=[put("gain 5", gain="5"), put("ch 2", mux="6"), put("init", **OF_INIT), READY]),
            dict(id="shutdown", kind="check", steps=[put("mode cont", mode="cont"), put("shutdown", mode="single"), READY, read]),
            dict(id="invalidate", kind="check", **DRIVER, steps=[
                ask("invalidate", more=dict(after=dict(config_state="UNKNOWN"))), put("recover", config_state="VERIFIED"), READY]),
            dict(id="busreset", kind="check", **DRIVER, steps=[
                *SET_OTHER, put("busreset confirm", **OF_CHIP, config_state="UNKNOWN"), put("recover", **OTHER, config_state="VERIFIED"), READY]),
            dict(id="busrecover", kind="check", steps=[put("busrecover confirm"), read]),
            dict(id="selftest", kind="test", command="selftest", limit_ms=30000),
            *([dict(id="absent", kind="check", state=["addr"], own=["addr", "used"], steps=[
                ask(f"addr {empty}", addr=empty, used=address), ask("init", "I2C_ERROR"), ask("status", state="UNINIT"), ask("read", "NOT_INITIALIZED"),
                ask("comp disable", effect="changed", addr=address),        # goes to the chip that has answered last
                ask(f"addr {address}"), put("init", **OF_INIT), READY])] if empty else []),
            # ------------------------------------------------ operations that "own poll" moves on
            dict(id="owner", kind="check", state=["addr", "own"], own=["used", "clock"], free=OWN, steps=[
                put("init", **OF_INIT), put("gain 5", gain="5"), ask("own unbind"), ask("own", bound="no", config_state="UNBOUND"), ask("read", "NOT_INITIALIZED"),
                ask("own bind"), ask("own", bound="yes", initialized="no", config_state="UNCONFIGURED", clock="no"),
                *by_hand("own init", (3, "changed"), (3, "changed"), (1, "none"),
                         end=dict(command=None, expect=dict(effect="changed"), after={**OF_INIT, "clock": "no"})), READY,
                *by_hand("own read 1", (1, "changed"), (0, "none"), (2, "none"),
                         end=dict(command=None, expect=dict(effect="changed", fields=dict(input="AIN1")), judge=voltage),
                         beside=[*refused("BUSY", "read", "gain 5", "own init"), ask("status", job="own read", config_state="APPLYING")]),
                *by_hand("own apply", (3, "changed"), (3, "changed")),
                *by_hand("own recover", (3, "changed"), (3, "changed"), (1, "none")),
                *by_hand("own shutdown", (2, "changed")),
                ask("own poll 1", "NO_JOB"), dict(wait_ms=0, after=dict(mux="5"))]),
            dict(id="cancel", kind="check", **DRIVER, steps=[
                put("ch 1", mux="5"), dict(command="config", save="at"),
                dict(command="stress 10000", job=True, limit_ms=3000000, cancel_ms=1000, expect=dict(code="CANCELLED", fields=dict(failed="0")), judge=voltage),
                ask("result", name="stress"), ask("status", job="none"), READY,
                dict(command="own read 2", job="steps"), ask("cancel", stopped="own read"), dict(command=None, expect=dict(code="CANCELLED", fields=dict(driver="before_effect"))), READY,
                dict(command="own read 2", job="steps"), ask("own poll 1", effect="changed"), ask("cancel", stopped="own read"),
                dict(command=None, expect=dict(code="CANCELLED", effect="changed"), after=dict(mux="6", config_state="UNKNOWN")),
                put("recover", mux="5", config_state="VERIFIED"), READY]),
            # ------------------------------------------------ commands that must do nothing
            dict(id="refused", kind="check", steps=[
                *refused("BAD_ARGUMENT", "read 0", "read 10001", "read x", "raw 1", "reg 4", "probe 0x07", "stress 0", "stress 100001", "addr 0x47"),
                *refused("UNKNOWN_COMMAND", "reset", "GAIN 1", "gain1")]),
            dict(id="refused_setting", kind="check", steps=[
                *refused("BAD_ARGUMENT", "ch 4", "ch -1", "diff 4", "gain", "gain -1", "gain 6", "gain 1 2", "rate -1", "rate 8", "mode fast", "start 8", "own read 4",
                         "own poll -1", "own poll 256"), dict(wait_ms=0, after={})]),
            dict(id="refused_load", kind="check", steps=[
                *refused("CONFIRM_MISSING", "comp queue 1", "comp th -1 1", "comp mode window", "comp pol high", "comp latch 1", "comp rdy", "wreg 1 0", "config write 0"),
                *refused("BAD_ARGUMENT", "comp queue 3 confirm", "comp th 5 confirm", "comp th -32769 0 confirm", "wreg 0 0 confirm", "wreg 4 0 confirm",
                         "config write 0x10000 confirm"),
                *refused("INVALID_PARAM", "comp th 5 -5 confirm"), dict(wait_ms=0, after={})]),
            dict(id="refused_bus", kind="check", steps=[*refused("CONFIRM_MISSING", "alert", "busreset", "busrecover"), dict(wait_ms=0, after={})]),
            # ------------------------------------------------ for a long time
            dict(id="mixed", kind="soak", cycles=10, cycle_ms=20000, fresh="ready, the bit of the chip that says the conversion has ended", cycle=[
                *START_CYCLE, read, put("mode cont", mode="cont"), *CONVERT[1:], dict(command="raw", judge=code), put("mode single", mode="single"),
                *CONVERT, dict(command="raw", judge=code), *CONVERT, dict(command="voltage", judge=voltage),
                put("rate 0", rate="0"), read, put("rate 7", rate="7"),
                stress(200, 60000, after={}),
                put("gain 0", gain="0"), read, put("gain 5", gain="5"), read,
                *by_hand("own apply", (3, "changed"), (3, "changed")), put("recover"), READY, ask("probe", addr=address), ask("health", total_failed="0")]),
            dict(id="reads", kind="soak", cycles=8, cycle_ms=5000, fresh="the driver only takes a value of a conversion that it has started",
                 cycle=[*START_CYCLE, read, stress(250, 40000, after={})]),
            dict(id="end", kind="check", command="health", expect=dict(fields=dict(online="yes", failures="0"))),
        ],
        not_tested=not_tested,
    )


if __name__ == "__main__":
    sys.exit(main(dict(normal=plan), __file__))

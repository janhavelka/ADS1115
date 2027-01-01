#!/usr/bin/env python3
"""Compare the driver tables with the code.

1. Every constant of CommandTable.h has a literal row in the native test.
2. The header table of writing calls names exactly the calls that write.
3. Every chip function of the data sheet has its README row, and each row names
   existing calls or says why there is none.
4. Every declared public call has a definition.
5. The console of the examples uses every public call, or one that does the same.

The check then breaks its own input in memory. Each fault must be found.
"""
from __future__ import annotations

import collections
import pathlib
import re

ROOT = pathlib.Path(__file__).resolve().parents[1]
HEADER = "include/ADS1115/ADS1115.h"
CONSTANT_RE = re.compile(r"^static constexpr uint(?:8|16)_t (\w+)\s*=", re.MULTILINE)
ROW_RE = re.compile(r'^\s*CONSTANT\((\w+), (?:0x[0-9A-F]+|\d+)U, "[^"]+"\)', re.MULTILINE)
BODY_RE = re.compile(
    r"^[\w:]+(?: [\w:]+)* \*?ADS1115::(\w+)\([^;{]*?\)(?: const)? \{\n(.*?)^\}",
    re.MULTILINE | re.DOTALL,
)
INLINE_RE = re.compile(r"\b(\w+)\([^;{}]*\)(?: const)?\s*\{([^{}]*)\}")
CALL_RE = re.compile(r"\b(\w+)\s*\(")
NAME_RE = re.compile(r"(\w+)\(\)")
DECLARATION_RE = re.compile(r"\b(\w+)\([^;{}()]*\)(?: const)?\s*;")
DEFINITION_RE = re.compile(
    r"^[\w:]+(?: [\w:]+)* \*?(?:ADS1115::)?(\w+)\([^;{}()]*\)(?: const)? \{", re.MULTILINE
)

# TI SBAS444E, read independently of the README: section and function with the
# call that must stand in the row. None: the driver has no call for it.
CHIP_FUNCTIONS = {
    "§7.3.1 Input multiplexer": "startRead",
    "§7.3.3 Full-scale range": "startRead",
    "§7.3.6 Data rate": "startApplyProfile",
    "§7.3.7 Comparator": "startApplyProfile",
    "§7.3.7 Clear a latched ALERT/RDY by reading the conversion data": "readLatestRaw",
    "§7.3.8 Conversion-ready output": "enableConversionReadyPin",
    "§7.3.9 SMBus alert response": "readAlertResponse",
    "§7.4.1 Reset by general call 06h": "generalCallReset",
    "§7.4.1 Power-up reset": None,
    "§7.4.2.1 Single-shot conversion and power-down": "startShutdown",
    "§7.4.2.2 Continuous conversion": "setMode",
    "§7.5.1 Interface reset after 25 ms of bus idle": None,
    "§7.5.1.1 Four addresses": "bind",
    "§7.5.1.3 High-speed mode": None,
    "§7.5.4 Two's complement output code": "takeResult",
    "§8.1.1 Address pointer": "writeRegister16",
    "§8.1.3 Operational status bit": "readConversionReady",
}

CONSOLE = "examples/common/Ads1115Console.cpp"
# Second names of a call, and the call that the console uses.
SAME_CALLS = {
    "cancelJob": "cancelActiveOperation",
    "conversionReady": "readConversionReady",
    "end": "unbind",
    "hardwareConfigDirty": "getSettings",
    "isHardwareConfigDirty": "getSettings",
    "isHardwareConfigUncertain": "getSettings",
    "lastConfigApplyError": "hardwareConfigDirtyError",
    "state": "driverState",
    "tick": "service",
    "writeRegister": "writeRegister16",
}

texts: dict[str, str] = {}


class CheckFailed(Exception):
    pass


def read(path: str) -> str:
    if path not in texts:
        texts[path] = (ROOT / path).read_text(encoding="utf-8")
    return texts[path]


def without_comments(text: str) -> str:
    return re.sub(r"//[^\n]*", "", text)


def fail(message: str) -> None:
    raise CheckFailed(message)


def compare(what: str, expected: set[str], found: set[str]) -> None:
    if expected != found:
        fail(f"{what}: missing {sorted(expected - found)}, unknown {sorted(found - expected)}")


def check_constants() -> int:
    constants = CONSTANT_RE.findall(read("include/ADS1115/CommandTable.h"))
    rows = ROW_RE.findall(read("test/test_driver/test_basic.cpp"))
    if not constants or len(rows) != len(set(rows)):
        fail("no constants found or a constant has two rows")
    compare("constants in the test table", set(constants), set(rows))
    return len(rows)


def public_calls() -> tuple[set[str], str]:
    text = read(HEADER)
    start = text.index("class ADS1115 {")
    public = text[start:text.index("\nprivate:", start)]
    code = without_comments(public)
    declared = set(re.findall(r"\b(\w+)\([^;{]*\)(?: const)?\s*(?:;|\{)", code))
    return declared - {"ADS1115", "deprecated"}, code


def writing_calls(public: set[str], header_code: str) -> set[str]:
    bodies: dict[str, str] = {}
    for name, body in BODY_RE.findall(without_comments(read("src/ADS1115.cpp"))):
        bodies[name] = bodies.get(name, "") + body
    for name, body in INLINE_RE.findall(header_code):
        bodies.setdefault(name, body)
    writers = {name for name, body in bodies.items() if "_config.i2cWrite(" in body}
    if not writers:
        fail("no write callback found in the driver source")
    while True:
        more = {
            name for name, body in bodies.items()
            if name not in writers and writers & set(CALL_RE.findall(body))
        }
        if not more:
            break
        writers |= more
    # A start call writes nothing itself, but it decides what poll() writes.
    return (writers & public) | {name for name in public if name.startswith("start")}


def check_writers(public: set[str], header_code: str) -> int:
    rows = re.findall(r"^/// \| (.+?) \| .+? \| .+? \|$", read(HEADER), re.MULTILINE)
    listed = {name for row in rows for name in NAME_RE.findall(row)}
    compare("writing calls in the header table", writing_calls(public, header_code), listed)
    return len(listed)


def check_chip_functions(public: set[str]) -> int:
    helpers = set(CALL_RE.findall(without_comments(read("include/ADS1115/Config.h"))))
    section = read("README.md").split("\n## Chip Functions\n", 1)
    if len(section) != 2:
        fail("README has no chip function table")
    rows = re.findall(r"^\| (§\S+) \| (.+?) \| (.+?) \|$", section[1].split("\n## ", 1)[0],
                      re.MULTILINE)
    found = [f"{place} {re.split('[,:]', function)[0]}" for place, function, _ in rows]
    compare("chip functions in the README", set(CHIP_FUNCTIONS), set(found))
    if len(found) != len(CHIP_FUNCTIONS):
        fail("a chip function has two rows")
    for key, (place, function, calls) in zip(found, rows):
        names = set(NAME_RE.findall(calls))
        if CHIP_FUNCTIONS[key] is not None and CHIP_FUNCTIONS[key] not in names:
            fail(f"{key}: {CHIP_FUNCTIONS[key]}() is missing")
        if names - public - helpers:
            fail(f"{place} {function}: unknown calls {sorted(names - public - helpers)}")
        if not names and not calls.startswith("No call: "):
            fail(f"{place} {function}: neither a call nor a reason")
    return len(rows)


def check_definitions(header_code: str) -> int:
    code = header_code + without_comments(read("include/ADS1115/Config.h"))
    code = re.sub(r"\{[^{}]*\}", "{}", code)  # An inline body is no declaration.
    declared = collections.Counter(DECLARATION_RE.findall(code))
    # Local helpers of the unnamed namespace can have the name of a public call.
    source = read("src/ADS1115.cpp").split("\n} // namespace\n", 1)
    if len(source) != 2:
        fail("the end of the unnamed namespace was not found")
    defined = collections.Counter(DEFINITION_RE.findall(without_comments(source[1])))
    if not declared or declared - defined:
        fail(f"declared without a definition: {sorted(declared - defined)}")
    return sum(declared.values())


def check_console(public: set[str]) -> int:
    used = set(re.findall(r"\badc\(\)\.(\w+)\(|\bd\.(\w+)\(", without_comments(read(CONSOLE))))
    names = {name for pair in used for name in pair if name} & public
    compare("public calls in the console", public, names | {
        name for name, same in SAME_CALLS.items() if same in names})
    return len(public)


def check_all() -> str:
    public, header_code = public_calls()
    constants = check_constants()
    writers = check_writers(public, header_code)
    functions = check_chip_functions(public)
    definitions = check_definitions(header_code)
    calls = check_console(public)
    return (f"{constants} constants, {writers} writing calls, {functions} chip functions, "
            f"{definitions} definitions, {calls} calls in the console")


def must_find(path: str, old: str, new: str, message: str) -> None:
    original = read(path)
    broken = re.sub(old, lambda _: new, original, count=1, flags=re.MULTILINE)
    if broken == original:
        fail(f"negative control changed nothing: {old}")
    texts[path] = broken
    try:
        check_all()
    except CheckFailed as error:
        if message not in str(error):
            fail(f"negative control for '{message}' found something else: {error}")
    else:
        fail(f"negative control not found: {message}")
    finally:
        texts[path] = original


def main() -> int:
    source = "src/ADS1115.cpp"
    alert_row = r"^\| §7\.3\.9 .*\n"
    try:
        summary = check_all()
        must_find("README.md", alert_row, "", "missing ['§7.3.9 SMBus alert response']")
        must_find("README.md", alert_row, "| §7.4.1 | Power-up reset | No call: twice. |\n",
                  "missing ['§7.3.9 SMBus alert response']")
        must_find("README.md", r"^\| §7\.3\.7 \| Clear .*\n", "", "missing ['§7.3.7 Clear")
        must_find("README.md", alert_row,
                  "| §7.3.9 | SMBus alert response | `probe()` |\n", "readAlertResponse() is missing")
        must_find("README.md", r"`rawToVoltage\(\)`", "`noSuchCall()`", "['noSuchCall']")
        must_find(source, r"^Status ADS1115::readAlertResponse\(", "Status ADS1115::other(",
                  "definition: ['readAlertResponse']")
        must_find(source, r"^bool ADS1115::isAlertRdyPinConfigured\(", "bool ADS1115::other(",
                  "definition: ['isAlertRdyPinConfigured']")
        must_find(source, r"^Status ADS1115::startConversion\(\)", "Status ADS1115::other()",
                  "definition: ['startConversion']")
        must_find(CONSOLE, r"adc\(\)\.readAlertResponse\(", "other(", "missing ['readAlertResponse']")
        must_find(CONSOLE, r"adc\(\)\.service\(", "other(", "missing ['service', 'tick']")
    except CheckFailed as error:
        print(f"Driver table check FAILED: {error}")
        return 1
    print(f"Driver table check PASSED: {summary}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

#!/usr/bin/env python3
"""Compare the driver tables with the code.

1. Every constant of CommandTable.h has a literal row in the native test.
2. The header table of writing calls names exactly the calls that write.
3. Every chip function in the README names existing calls, or says why not.
"""
from __future__ import annotations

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


def read(path: str) -> str:
    return (ROOT / path).read_text(encoding="utf-8")


def without_comments(text: str) -> str:
    return re.sub(r"//[^\n]*", "", text)


def fail(message: str) -> None:
    print(f"Driver table check FAILED: {message}")
    raise SystemExit(1)


def compare(what: str, expected: set[str], found: set[str]) -> None:
    if expected != found:
        fail(f"{what}: missing {sorted(expected - found)}, unknown {sorted(found - expected)}")


def check_constants() -> int:
    constants = CONSTANT_RE.findall(read("include/ADS1115/CommandTable.h"))
    rows = ROW_RE.findall(read("test/test_basic.cpp"))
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
    if not rows:
        fail("the chip function table is empty")
    for place, function, calls in rows:
        names = set(NAME_RE.findall(calls))
        if names - public - helpers:
            fail(f"{place} {function}: unknown calls {sorted(names - public - helpers)}")
        if not names and not calls.startswith("No call: "):
            fail(f"{place} {function}: neither a call nor a reason")
    return len(rows)


def main() -> int:
    public, header_code = public_calls()
    constants = check_constants()
    writers = check_writers(public, header_code)
    functions = check_chip_functions(public)
    print(f"Driver table check PASSED: {constants} constants, {writers} writing calls, "
          f"{functions} chip functions")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())

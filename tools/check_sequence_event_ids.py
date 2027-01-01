#!/usr/bin/env python3
"""Check that every event filter in sequences/*.seq names the event its ID selects.

SET_ID_FILTER takes a raw event ID (instance base ID + event index), so a wrong index
or a moved base ID silently filters another event. Each filter line must end in a
comment that starts with the event's full dictionary name, for example
`; ComCcsdsLora.spacePacketDeframer.InvalidLength`.
"""

import argparse
import json
import re
import sys
from pathlib import Path

FILTER_CMD = re.compile(r"\bSET_ID_FILTER\b")
FILTER = re.compile(
    r"^\s*\S+\s+\S*SET_ID_FILTER\b[\s,]*(0[xX][0-9a-fA-F]+|\d+)[^;]*(?:;\s*(\S*))?"
)


def check_sequences(
    dictionary_path: Path, sequence_paths: list[Path]
) -> tuple[int, list[str]]:
    """Validate all SET_ID_FILTER lines across sequence_paths against dictionary_path."""
    dictionary = json.loads(dictionary_path.read_text(encoding="utf-8"))
    events = {event["id"]: event["name"] for event in dictionary["events"]}
    errors: list[str] = []
    checked = 0
    for path in sequence_paths:
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            stripped = line.lstrip()
            if not stripped or stripped.startswith(";"):
                continue
            code_part = line.split(";", 1)[0]
            if not FILTER_CMD.search(code_part):
                continue
            match = FILTER.search(line)
            if not match:
                errors.append(
                    f"{path}:{number}: malformed SET_ID_FILTER line: {stripped}"
                )
                continue
            checked += 1
            event_id, named = int(match.group(1), 0), match.group(2) or ""
            actual = events.get(event_id, f"no event with ID {event_id}")
            if named != actual:
                errors.append(
                    f"{path}:{number}: ID {event_id} is {actual}, comment says {named or 'nothing'}"
                )
    if checked == 0 and not errors:
        errors.append(
            "no SET_ID_FILTER lines found; the checker is reading the wrong files"
        )
    return checked, errors


def main(argv: list[str] | None = None) -> int:
    """CLI entry point for checking sequence SET_ID_FILTER event IDs."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("dictionary", type=Path, help="built *TopologyDictionary.json")
    parser.add_argument("sequences", type=Path, nargs="+", help="sequence files")
    options = parser.parse_args(argv)

    checked, errors = check_sequences(options.dictionary, options.sequences)
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        print("Name the filtered event in the comment, or fix the ID.", file=sys.stderr)
        return 1
    print(f"sequence event filters hold: {checked} filters")
    return 0


if __name__ == "__main__":
    sys.exit(main())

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

FILTER = re.compile(
    r"^\s*\S+\s+\S*SET_ID_FILTER\b[\s,]*(0[xX][0-9a-fA-F]+|\d+)[^;]*(?:;\s*(\S*))?"
)


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("dictionary", type=Path, help="built *TopologyDictionary.json")
    parser.add_argument("sequences", type=Path, nargs="+", help="sequence files")
    options = parser.parse_args()

    dictionary = json.loads(options.dictionary.read_text(encoding="utf-8"))
    events = {event["id"]: event["name"] for event in dictionary["events"]}
    errors = []
    checked = 0
    for path in options.sequences:
        for number, line in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
            match = FILTER.search(line)
            if not match:
                continue
            checked += 1
            event_id, named = int(match.group(1), 0), match.group(2) or ""
            actual = events.get(event_id, f"no event with ID {event_id}")
            if named != actual:
                errors.append(
                    f"{path}:{number}: ID {event_id} is {actual}, comment says {named or 'nothing'}"
                )
    if checked == 0:
        errors.append(
            "no SET_ID_FILTER lines found; the checker is reading the wrong files"
        )
    for error in errors:
        print(error, file=sys.stderr)
    if errors:
        print("Name the filtered event in the comment, or fix the ID.", file=sys.stderr)
        return 1
    print(f"sequence event filters hold: {checked} filters")
    return 0


if __name__ == "__main__":
    sys.exit(main())

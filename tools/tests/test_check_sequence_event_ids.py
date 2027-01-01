"""Unit tests for tools/check_sequence_event_ids.py."""

import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import check_sequence_event_ids as checker  # noqa: E402


def _write_dict(tmp_path: Path) -> Path:
    dictionary = tmp_path / "TopologyDictionary.json"
    dictionary.write_text(
        json.dumps(
            {
                "events": [
                    {
                        "id": 570462208,
                        "name": "ComCcsdsLora.apidManager.UnexpectedSequenceCount",
                    },
                    {
                        "id": 0x2200B001,
                        "name": "ComCcsdsLora.spacePacketDeframer.InvalidLength",
                    },
                ]
            }
        ),
        encoding="utf-8",
    )
    return dictionary


def test_valid_decimal_and_hex_ids_pass(tmp_path: Path):
    """Decimal and hexadecimal SET_ID_FILTER IDs matching comments pass."""
    dictionary = _write_dict(tmp_path)
    seq = tmp_path / "valid.seq"
    seq.write_text(
        "R00:00:10 CdhCore.events.SET_ID_FILTER, 570462208, ENABLED ; ComCcsdsLora.apidManager.UnexpectedSequenceCount\n"
        "R00:00:00 CdhCore.events.SET_ID_FILTER, 0x2200B001, ENABLED ; ComCcsdsLora.spacePacketDeframer.InvalidLength\n",
        encoding="utf-8",
    )
    checked, errors = checker.check_sequences(dictionary, [seq])
    assert checked == 2
    assert errors == []
    assert checker.main([str(dictionary), str(seq)]) == 0


def test_comments_with_and_without_space_are_ignored(tmp_path: Path):
    """Commented-out SET_ID_FILTER lines, including `;R00:00:00` with no space, are skipped."""
    dictionary = _write_dict(tmp_path)
    seq = tmp_path / "comments.seq"
    seq.write_text(
        ";R00:00:00 CdhCore.events.SET_ID_FILTER, 999999, ENABLED ; Wrong.Event\n"
        "  ; R00:00:00 CdhCore.events.SET_ID_FILTER, BAD_ID, ENABLED ; Also.Ignored\n"
        "R00:00:00 CdhCore.cmdDisp.CMD_NO_OP ; mentions SET_ID_FILTER only in comment\n"
        "R00:00:10 CdhCore.events.SET_ID_FILTER, 570462208, ENABLED ; ComCcsdsLora.apidManager.UnexpectedSequenceCount\n",
        encoding="utf-8",
    )
    checked, errors = checker.check_sequences(dictionary, [seq])
    assert checked == 1
    assert errors == []


def test_malformed_non_numeric_id_is_rejected(tmp_path: Path):
    """Active SET_ID_FILTER lines with non-numeric IDs fail instead of being silently ignored."""
    dictionary = _write_dict(tmp_path)
    seq = tmp_path / "malformed.seq"
    seq.write_text(
        "R00:00:00 CdhCore.events.SET_ID_FILTER, BAD_ID, ENABLED ; ComCcsdsLora.apidManager.UnexpectedSequenceCount\n",
        encoding="utf-8",
    )
    checked, errors = checker.check_sequences(dictionary, [seq])
    assert checked == 0
    assert len(errors) == 1
    assert "malformed SET_ID_FILTER line" in errors[0]
    assert checker.main([str(dictionary), str(seq)]) == 1


def test_mismatched_unknown_and_missing_comments_fail(tmp_path: Path):
    """Wrong comment name, unknown ID, and missing comment each produce an error."""
    dictionary = _write_dict(tmp_path)
    seq = tmp_path / "bad.seq"
    seq.write_text(
        "R00:00:00 CdhCore.events.SET_ID_FILTER, 570462208, ENABLED ; Wrong.Name\n"
        "R00:00:00 CdhCore.events.SET_ID_FILTER, 12345, ENABLED ; Some.Event\n"
        "R00:00:00 CdhCore.events.SET_ID_FILTER, 570462208, ENABLED\n",
        encoding="utf-8",
    )
    checked, errors = checker.check_sequences(dictionary, [seq])
    assert checked == 3
    assert len(errors) == 3
    assert "comment says Wrong.Name" in errors[0]
    assert "no event with ID 12345" in errors[1]
    assert "comment says nothing" in errors[2]


def test_no_filters_fails(tmp_path: Path):
    """A sequence with zero SET_ID_FILTER lines fails so wrong inputs are caught."""
    dictionary = _write_dict(tmp_path)
    seq = tmp_path / "empty.seq"
    seq.write_text("R00:00:00 CdhCore.cmdDisp.CMD_NO_OP\n", encoding="utf-8")
    checked, errors = checker.check_sequences(dictionary, [seq])
    assert checked == 0
    assert len(errors) == 1
    assert "no SET_ID_FILTER lines found" in errors[0]

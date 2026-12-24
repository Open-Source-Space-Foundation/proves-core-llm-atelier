"""Tests for tools/agent_metrics.py: the ledger format and the numbers built from it."""

import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from agent_metrics import (  # noqa: E402
    BenchRun,
    PullMetrics,
    apply_bench_records,
    apply_costs,
    attach_bench,
    board_result,
    build_rounds,
    find_reverts,
    find_ticket,
    parse_bench,
    parse_cost,
    parse_record,
    run_kind,
    split_shared_sessions,
    summarize,
    summarize_bench,
)

ROUND_1 = """VERDICT: changes requested

Prose for the human reader.

<!-- agent-review
{"findings": [
  {"id": "B1", "severity": "blocking", "category": "bug"},
  {"id": "N1", "severity": "non-blocking", "category": "style"},
  {"id": "N2", "severity": "non-blocking", "category": "test-gap"}
]}
-->
"""

ROUND_2 = """<!-- agent-review
{"findings": [], "resolved": {"B1": "fixed", "N1": "rejected", "N2": "fixed"}}
-->"""

# PR 8's round 1 review, written before the ledger existed.
LEGACY = "VERDICT: CHANGES REQUESTED (1 blocking, 3 non-blocking)\n\nIndependent review, round 1"


def pull(number, rounds, merged="2026-12-18T17:41:43Z"):
    return PullMetrics(
        number=number,
        title="t",
        created_at="2026-12-18T16:53:33Z",
        merged_at=merged,
        ticket="",
        ticket_opened_at="2026-12-18T16:36:50Z",
        ticket_source="marker",
        rounds=rounds,
    )


def records(*bodies):
    return [
        {"at": f"2026-12-18T17:0{i}:00Z", "commit": f"c{i}", "body": b}
        for i, b in enumerate(bodies)
    ]


def test_ledger_record_reads_findings_and_outcomes():
    findings, resolved = parse_record(ROUND_1)
    assert [(f.id, f.severity, f.category) for f in findings] == [
        ("B1", "blocking", "bug"),
        ("N1", "non-blocking", "style"),
        ("N2", "non-blocking", "test-gap"),
    ]
    assert parse_record(ROUND_2) == (
        (),
        (("B1", "fixed"), ("N1", "rejected"), ("N2", "fixed")),
    )


def test_legacy_verdict_counts_findings_without_categories():
    findings, _ = parse_record(LEGACY)
    assert [f.severity for f in findings].count("blocking") == 1
    assert [f.severity for f in findings].count("non-blocking") == 3
    assert {f.category for f in findings} == {"unclassified"}


def test_ordinary_comment_is_not_a_round():
    assert parse_record("Loop timing log (UTC)\n- 16:36:50 start") is None
    assert parse_record("The VERDICT: is mentioned mid-line") is None


@pytest.mark.parametrize(
    "body",
    [
        '<!-- agent-review {"findings": [{"severity": "major", "category": "bug"}]} -->',
        '<!-- agent-review {"findings": [{"severity": "blocking", "category": "vibes"}]} -->',
        '<!-- agent-review {"findings": [], "resolved": {"B1": "ignored"}} -->',
        '<!-- agent-review {"findings": [} -->',
    ],
)
def test_malformed_ledger_fails_loudly(body):
    with pytest.raises(ValueError):  # json.JSONDecodeError is a ValueError
        parse_record(body)


def test_rounds_follow_time_and_skip_other_comments():
    # Fed newest first: order comes from the timestamps, not the list.
    rounds = build_rounds(records(ROUND_1, "chatter", ROUND_2)[::-1])
    assert [r.number for r in rounds] == [1, 2]
    assert rounds[0].blocking == 1 and rounds[1].blocking == 0
    assert pull(8, rounds).rounds_to_pass == 2


def test_summary_reports_pass_rates_findings_and_outcomes():
    two_rounds = pull(8, build_rounds(records(ROUND_1, ROUND_2)))
    one_round = pull(9, build_rounds(records(ROUND_2)))
    open_pr = pull(10, build_rounds(records(ROUND_1)), merged=None)
    unreviewed = pull(11, [])
    summary = summarize([two_rounds, one_round, open_pr, unreviewed])

    assert summary["reviewed_prs"] == 3
    assert summary["merged_reviewed_prs"] == 2
    assert summary["merged_after_at_most_n_rounds_pct"] == {
        "round_1": 50.0,
        "round_2": 100.0,
        "round_3": 100.0,
    }
    first = summary["findings_by_round"]["1"]
    assert first["severity"] == {"blocking": 2, "non-blocking": 4}
    assert first["category"] == {"bug": 2, "style": 2, "test-gap": 2}
    # Outcomes land on the round that raised the finding. PR 9's round 1 resolves
    # ids it never raised, so they count nowhere.
    assert first["outcome"] == {"fixed": 2, "rejected": 1}
    assert summary["median_ticket_to_merge_h"] == 1.08


def test_ticket_from_marker_or_closing_keyword():
    marker = '<!-- agent-ticket {"id": "B05", "opened": "2026-12-24T07:00:00Z"} -->'
    assert find_ticket(marker) == ("B05", None, "2026-12-24T07:00:00Z")
    assert find_ticket("Fixes #42 and more") == ("#42", 42, None)
    assert find_ticket("no ticket") == ("", None, None)


def test_cost_keeps_latest_record_per_session_and_sums_sessions():
    pr = pull(14, build_rounds(records(ROUND_1, ROUND_2)))
    apply_costs(
        pr,
        records(
            '<!-- agent-cost {"session": "s1", "role": "fixer", "usd": 4.0} -->',
            '<!-- agent-cost {"session": "s2", "role": "reviewer", "usd": 1.5} -->',
            '<!-- agent-cost {"session": "s1", "role": "fixer", "usd": 6.25} -->',
        ),
    )
    assert pr.cost_usd == 7.75
    summary = summarize([pr, pull(15, build_rounds(records(ROUND_2)))])
    assert summary["costed_prs"] == 1
    assert summary["median_cost_usd"] == 7.75
    assert summary["cost_usd_by_role"] == {"fixer": 6.25, "reviewer": 1.5}


def test_cost_record_needs_a_known_role():
    assert parse_cost("no record") is None
    with pytest.raises(ValueError):
        parse_cost('<!-- agent-cost {"session": "s", "role": "boss", "usd": 1} -->')


def test_session_shared_by_two_prs_is_not_counted_twice():
    first = pull(14, build_rounds(records(ROUND_2)))
    second = pull(18, build_rounds(records(ROUND_2)))
    cost = '<!-- agent-cost {{"session": "s1", "role": "fixer", "usd": {}}} -->'
    apply_costs(
        first,
        [{"at": "2026-12-24T08:50:00Z", "commit": "", "body": cost.format(12.16)}],
    )
    apply_costs(
        second,
        [{"at": "2026-12-24T09:20:00Z", "commit": "", "body": cost.format(19.90)}],
    )
    split_shared_sessions([second, first])
    assert (first.cost_usd, second.cost_usd) == (12.16, 7.74)


def test_cost_record_without_a_number_is_skipped():
    pr = pull(19, build_rounds(records(ROUND_2)))
    apply_costs(
        pr,
        records(
            '<!-- agent-cost {"session": "s", "role": "fixer", "usd": null} -->',
            '<!-- agent-cost {"session": "s", "role": "fixer", "usd": 3.5} -->',
        ),
    )
    assert pr.cost_usd == 3.5


def job(name, conclusion):
    return {"name": name, "conclusion": conclusion}


def test_bench_run_counts_only_board_jobs_that_ran():
    # A PR push outside the gate skips every job, and GitHub shows the run as green.
    assert (
        board_result([job("build", "skipped"), job("integration-uart", "skipped")])
        is None
    )
    assert (
        board_result([job("build", "success"), job("integration-uart", "cancelled")])
        is None
    )
    assert board_result([job("build", "failure")]) is None
    assert board_result(
        [job("integration-uart", "success"), job("integration-radio", "success")]
    )
    assert (
        board_result(
            [job("integration-uart", "failure"), job("integration-radio", "success")]
        )
        is False
    )


def test_probes_on_scratch_branches_are_not_bench_results():
    def run(event, branch):
        return {"event": event, "head_branch": branch}

    assert run_kind(run("workflow_dispatch", "scratch/probe-14")) is None
    assert run_kind(run("workflow_dispatch", "batch/audit-wave-2")) == "batch"
    assert run_kind(run("pull_request", "batch/audit-wave-1")) == "batch"
    assert run_kind(run("pull_request", "claude/b19-fix")) == "label"
    assert run_kind(run("push", "main")) == "main"


def test_revert_commit_names_the_reverted_pr():
    merge = "739870a3" + "0" * 32
    other = "1" * 40
    commits = [
        # git writes the full sha; the revert of PR 13 was hand-edited to 8 characters.
        {
            "sha": "3356878",
            "commit": {
                "message": 'Revert "fix (#13)"\n\nThis reverts commit 739870a3.'
            },
        },
        {
            "sha": "aaaaaaa",
            "commit": {"message": f'Revert "x (#9)"\n\nThis reverts commit {other}.'},
        },
        {"sha": "2d02fb5", "commit": {"message": "Report failed IMU reads (#17)"}},
    ]
    assert find_reverts(commits, {merge: 13, other: 9}) == {13: "3356878", 9: "aaaaaaa"}


def test_bench_record_needs_a_known_cause():
    assert parse_bench(
        '<!-- agent-bench {"run": 51554227719, "cause": "unproven"} -->'
    ) == (
        51554227719,
        "unproven",
    )
    with pytest.raises(ValueError):
        parse_bench('<!-- agent-bench {"run": 1, "cause": "flaky"} -->')
    p = pull(13, [])
    apply_bench_records(p, records('<!-- agent-bench {"run": 1, "cause": "flaky"} -->'))
    assert p.bench_records == {}


def test_bench_outcomes_and_failure_causes():
    reverted = pull(13, build_rounds(records(ROUND_2)))
    reverted.reverted_by = "3356878"
    reverted.bench_records = {1: "unproven"}
    caught = pull(18, build_rounds(records(ROUND_2)))
    caught.bench_records = {3: "pr"}
    clean = pull(17, build_rounds(records(ROUND_2)))
    waiting = pull(31, build_rounds(records(ROUND_2)))
    runs = [
        BenchRun(
            1, "2026-12-24T09:19:51Z", "batch", "batch/audit-wave-1", False, (13, 17)
        ),
        BenchRun(2, "2026-12-24T09:43:13Z", "batch", "batch/audit-wave-1", True, (17,)),
        BenchRun(
            3, "2026-12-24T15:20:33Z", "batch", "batch/audit-wave-1", False, (17, 18)
        ),
        BenchRun(4, "2026-12-24T15:21:50Z", "label", "fix/b08", False, (22,)),
    ]
    pulls = [reverted, caught, clean, waiting]
    runs = attach_bench(pulls, runs)
    assert [r.causes for r in runs] == [("unproven",), (), ("pr",), ()]
    assert clean.bench_passed == [2] and clean.bench_failed == [1, 3]
    assert [p.bench_outcome for p in pulls] == [
        "reverted",
        "bench-caught",
        "passed",
        "pending",
    ]
    assert summarize_bench(pulls, runs) == {
        "board_runs": 4,
        "board_runs_by_kind": {
            "batch": {"passed": 1, "failed": 2},
            "label": {"passed": 0, "failed": 1},
        },
        "failed_runs_by_cause": {"unproven": 1, "pr": 1, "untriaged": 1},
        "merged_reviewed_prs_by_bench_outcome": {
            "reverted": 1,
            "bench-caught": 1,
            "passed": 1,
            "pending": 1,
        },
    }

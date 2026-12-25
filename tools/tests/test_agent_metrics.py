"""Tests for tools/agent_metrics.py: the ledger format and the numbers built from it."""

import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

import agent_metrics  # noqa: E402
from agent_metrics import (  # noqa: E402
    BenchRun,
    GitHubAPIError,
    PullMetrics,
    _gh_api,
    apply_bench_records,
    apply_costs,
    attach_bench,
    attribute_batch_prs,
    board_result,
    build_bench_runs,
    build_rounds,
    check,
    collect_bench,
    find_reverts,
    find_ticket,
    gh_get,
    parse_bench,
    parse_cost,
    parse_record,
    render_markdown,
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


def pull(
    number,
    rounds,
    merged="2026-12-18T17:41:43Z",
    *,
    base="",
    merge_commit="",
):
    return PullMetrics(
        number=number,
        title="t",
        created_at="2026-12-18T16:53:33Z",
        merged_at=merged,
        ticket="",
        ticket_opened_at="2026-12-18T16:36:50Z",
        ticket_source="marker",
        rounds=rounds,
        base=base,
        merge_commit=merge_commit,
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
            '<!-- agent-cost {"session": "s", "role": "fixer", "usd": true} -->',
            '<!-- agent-cost {"session": "s", "role": "fixer", "usd": 3.5} -->',
        ),
    )
    assert pr.cost_usd == 3.5


def job(name, conclusion, started_at=None, completed_at=None):
    data = {"name": name, "conclusion": conclusion}
    if started_at is not None:
        data["started_at"] = started_at
    if completed_at is not None:
        data["completed_at"] = completed_at
    return data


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
    assert (
        board_result(
            [job("integration-uart", "success"), job("integration-radio", "success")]
        )
        is True
    )
    assert (
        board_result(
            [job("integration-uart", "failure"), job("integration-radio", "success")]
        )
        is False
    )


@pytest.mark.parametrize(
    "jobs",
    [
        [job("integration-uart", "success"), job("integration-radio", "timed_out")],
        [job("integration-uart", "timed_out"), job("integration-radio", "timed_out")],
        [job("integration-uart", "timed_out"), job("integration-radio", "skipped")],
        [
            job("integration-uart", "success"),
            job(
                "integration-radio",
                "cancelled",
                "2026-12-24T10:00:00Z",
                "2026-12-24T10:31:00Z",
            ),
        ],
        [
            job(
                "integration-uart",
                "cancelled",
                "2026-12-24T10:00:00Z",
                "2026-12-24T10:31:00Z",
            ),
            job(
                "integration-radio",
                "cancelled",
                "2026-12-24T10:00:00Z",
                "2026-12-24T10:31:00Z",
            ),
        ],
        [
            job("integration-uart", "success"),
            job("integration-radio", "action_required"),
        ],
        [job("integration-uart", "success"), job("integration-radio", None)],
    ],
)
def test_board_result_treats_timeouts_and_partial_aborts_as_failed(jobs):
    assert board_result(jobs) is False


@pytest.mark.parametrize(
    "jobs",
    [
        [
            job("integration-uart", "success"),
            job(
                "integration-radio",
                "cancelled",
                "2026-12-24T10:00:00Z",
                "2026-12-24T10:02:00Z",
            ),
        ],
        [
            job(
                "integration-uart",
                "cancelled",
                "2026-12-24T10:00:00Z",
                "2026-12-24T10:05:00Z",
            ),
            job(
                "integration-radio",
                "cancelled",
                "2026-12-24T10:00:00Z",
                "2026-12-24T10:05:00Z",
            ),
        ],
        [
            job("integration-uart", "cancelled"),
            job("integration-radio", "cancelled", "not-a-timestamp", "bad"),
        ],
    ],
)
def test_board_result_ignores_non_timeout_cancellations(jobs):
    assert board_result(jobs) is None


def test_probes_on_scratch_branches_are_not_bench_results():
    def run(event, branch):
        return {"event": event, "head_branch": branch}

    assert run_kind(run("workflow_dispatch", "scratch/probe-14")) is None
    assert run_kind(run("pull_request", "scratch/probe-14")) is None
    assert run_kind(run("push", "scratch/probe-14")) is None
    assert run_kind(run("workflow_dispatch", "batch/audit-wave-2")) == "batch"
    assert run_kind(run("pull_request", "batch/audit-wave-1")) == "batch"
    assert run_kind(run("pull_request", "claude/b19-fix")) == "label"
    assert run_kind(run("push", "main")) == "main"
    assert run_kind(run("workflow_dispatch", "main")) == "main"
    assert run_kind(run("workflow_dispatch", None)) is None
    assert run_kind(run("pull_request", None)) == "label"


def test_revert_commit_names_the_reverted_pr():
    merge = "739870a3" + "0" * 32
    other = "1" * 40
    commits = [
        # git writes the full sha; a hand-edited message may shorten or upcase it.
        {
            "sha": "3356878",
            "commit": {
                "message": 'Revert "fix (#13)"\n\nThis reverts commit 739870A3.'
            },
        },
        {
            "sha": "bbbbbbb",
            "commit": {
                "message": 'Revert "fix (#13)" on main\n\nThis reverts commit 739870a3.'
            },
        },
        {
            "sha": "aaaaaaa",
            "commit": {"message": f'Revert "x (#9)"\n\nThis reverts commit {other}.'},
        },
        {"sha": "2d02fb5", "commit": {"message": "Report failed IMU reads (#17)"}},
    ]
    assert find_reverts(commits, {merge: 13, other: 9, "": 99}) == {
        13: ("3356878", "bbbbbbb"),
        9: ("aaaaaaa",),
    }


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


@pytest.mark.parametrize(
    "payload",
    [
        '{"run": null, "cause": "pr"}',
        '{"run": true, "cause": "pr"}',
        '{"run": false, "cause": "pr"}',
        '{"run": 1.9, "cause": "pr"}',
        '{"run": "123", "cause": "pr"}',
        '{"run": 0, "cause": "pr"}',
        '{"run": -5, "cause": "pr"}',
        '{"run": [1], "cause": "pr"}',
        '{"cause": "pr"}',
    ],
)
def test_parse_bench_rejects_invalid_run_types(payload):
    body = f"<!-- agent-bench {payload} -->"
    with pytest.raises(ValueError):
        parse_bench(body)
    p = pull(13, [])
    apply_bench_records(p, records(body))
    assert p.bench_records == {}


def test_apply_bench_records_handles_multi_marker_and_supersedes_unproven():
    p = pull(20, [])
    # Out-of-order timestamps, two markers in one comment, plus a malformed marker.
    apply_bench_records(
        p,
        [
            {
                "at": "2026-12-24T10:00:00Z",
                "commit": "",
                "body": (
                    '<!-- agent-bench {"run": 100, "cause": "older-bug"} -->\n'
                    '<!-- agent-bench {"run": 100, "cause": "bench-fault"} -->\n'
                    '<!-- agent-bench {"run": null, "cause": "pr"} -->'
                ),
            },
            {
                "at": "2026-12-24T09:00:00Z",
                "commit": "",
                "body": '<!-- agent-bench {"run": 100, "cause": "unproven"} -->',
            },
        ],
    )
    assert p.bench_records == {100: ["bench-fault", "older-bug"]}
    runs = attach_bench(
        [p],
        [BenchRun(100, "2026-12-24T09:00:00Z", "batch", "batch/w1", False, (13,))],
    )
    assert runs[0].causes == ("bench-fault", "older-bug")
    assert summarize_bench([p], runs)["failed_runs_by_cause"] == {
        "bench-fault": 1,
        "older-bug": 1,
    }


def test_bench_outcomes_and_failure_causes():
    reverted = pull(13, build_rounds(records(ROUND_2)))
    reverted.reverted_by = ["3356878"]
    reverted.bench_records = {1: ["unproven"]}
    caught = pull(18, build_rounds(records(ROUND_2)))
    caught.bench_records = {3: ["pr"], 2: ["older-bug"]}
    batch_pr = pull(20, [])
    batch_pr.bench_records = {3: ["unproven"]}
    clean = pull(17, build_rounds(records(ROUND_2)))
    waiting = pull(31, build_rounds(records(ROUND_2)))
    open_pr = pull(32, build_rounds(records(ROUND_2)), merged=None)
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
    pulls = [reverted, caught, batch_pr, clean, waiting, open_pr]
    # Calling attach_bench twice is idempotent and drops unproven when pr is recorded.
    runs = attach_bench(pulls, runs)
    runs = attach_bench(pulls, runs)
    # Run 2 passed so it gets no causes; run 3 has pr superseding batch PR's unproven.
    assert [r.causes for r in runs] == [("unproven",), (), ("pr",), ()]
    assert clean.bench_passed == [2]
    assert not hasattr(clean, "bench_failed")
    assert [p.bench_outcome for p in [reverted, caught, clean, waiting]] == [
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


def test_attribute_batch_prs_scopes_to_batch_same_second_and_reverts():
    wave1_fix = pull(
        10,
        [],
        merged="2026-12-20T10:00:00Z",
        base="batch/wave-1",
        merge_commit="aaa1111",
    )
    same_sec = pull(
        21,
        [],
        merged="2026-12-24T10:00:00Z",
        base="batch/wave-2",
        merge_commit="bbb2222",
    )
    reverted = pull(
        22,
        [],
        merged="2026-12-24T09:50:00Z",
        base="batch/wave-2",
        merge_commit="ccc3333",
    )
    later = pull(
        23,
        [],
        merged="2026-12-24T10:05:00Z",
        base="batch/wave-2",
        merge_commit="ddd4444",
    )
    no_sha = pull(
        24,
        [],
        merged="2026-12-24T09:00:00Z",
        base="batch/wave-2",
        merge_commit="",
    )
    unmerged = pull(
        25,
        [],
        merged=None,
        base="batch/wave-2",
        merge_commit="eee5555",
    )
    ancestry = {
        # wave1_fix IS an ancestor of wave2_head (wave-1 merged into main first),
        # but must NOT be attributed to wave-2 runs.
        ("aaa1111", "wave2_head"): True,
        ("bbb2222", "wave2_head"): True,
        ("ccc3333", "wave2_head"): True,
        ("rev_on_main", "wave2_head"): False,
        ("rev_on_wave2", "wave2_head"): True,
    }
    checked = []

    def is_ancestor(sha, head):
        checked.append((sha, head))
        return ancestry.get((sha, head), False)

    reverts = {22: ("rev_on_main", "rev_on_wave2")}
    prs = attribute_batch_prs(
        "batch/wave-2",
        "wave2_head",
        "2026-12-24T10:00:00Z",
        [wave1_fix, same_sec, reverted, later, no_sha, unmerged],
        reverts,
        is_ancestor,
    )
    assert prs == (21,)
    # Never called is_ancestor for wave1_fix, later, no_sha, or unmerged.
    assert ("aaa1111", "wave2_head") not in checked
    assert ("ddd4444", "wave2_head") not in checked
    assert ("", "wave2_head") not in checked
    assert ("eee5555", "wave2_head") not in checked


def test_build_bench_runs_handles_timeouts_and_conclusion_guard():
    workflow_runs = [
        {
            "id": 101,
            "event": "pull_request",
            "head_branch": "batch/wave-1",
            "head_sha": "h1",
            "created_at": "2026-12-24T10:00:00Z",
            "conclusion": "timed_out",
        },
        {
            "id": 102,
            "event": "workflow_dispatch",
            "head_branch": "main",
            "head_sha": "h2",
            "created_at": "2026-12-24T11:00:00Z",
            "conclusion": "failure",
        },
        # Duplicate id from page shift is ignored.
        {
            "id": 101,
            "event": "pull_request",
            "head_branch": "batch/wave-1",
            "head_sha": "h1",
            "created_at": "2026-12-24T10:00:00Z",
            "conclusion": "timed_out",
        },
    ]
    jobs = {
        101: [job("integration-uart", "timed_out")],
        # Even if only one board job succeeded and the other skipped, run conclusion
        # failure prevents marking the run passed=True.
        102: [
            job("integration-uart", "success"),
            job("integration-radio", "skipped"),
        ],
    }
    runs = build_bench_runs(
        workflow_runs,
        [],
        {},
        jobs_for_run=lambda rid: jobs[rid],
        is_ancestor=lambda _s, _h: False,
        pulls_for_run=lambda _r: (99,),
    )
    assert [(r.id, r.kind, r.passed, r.prs) for r in runs] == [
        (101, "batch", False, ()),
        (102, "main", False, (99,)),
    ]


def test_build_bench_runs_distinguishes_cancelled_timeouts_from_manual_cancels():
    t0 = "2026-12-24T10:00:00Z"
    t_31m = "2026-12-24T10:31:00Z"
    t_2m = "2026-12-24T10:02:00Z"

    def make_run(rid, created_at, conclusion):
        return {
            "id": rid,
            "event": "pull_request",
            "head_branch": "batch/wave-1",
            "head_sha": f"h{rid}",
            "created_at": created_at,
            "conclusion": conclusion,
        }

    workflow_runs = [
        # UART timed out as cancelled (31m) + radio succeeded -> failed
        make_run(201, "2026-12-24T10:00:00Z", "cancelled"),
        # Both timed out as cancelled (31m) -> failed
        make_run(202, "2026-12-24T11:00:00Z", "cancelled"),
        # Manual cancel: UART succeeded + radio cancelled after 2m -> dropped
        make_run(203, "2026-12-24T12:00:00Z", "cancelled"),
        # Both cancelled <30m or missing timestamps -> dropped
        make_run(204, "2026-12-24T13:00:00Z", "cancelled"),
        make_run(205, "2026-12-24T14:00:00Z", "cancelled"),
        # Cancelled run whose only non-skipped board job succeeded -> dropped (never passed)
        make_run(206, "2026-12-24T15:00:00Z", "cancelled"),
        # Failure run: UART timed out as cancelled (31m) + radio failed -> failed
        make_run(207, "2026-12-24T16:00:00Z", "failure"),
    ]
    jobs = {
        201: [
            job("integration-uart", "cancelled", t0, t_31m),
            job("integration-radio", "success", t0, t_2m),
        ],
        202: [
            job("integration-uart", "cancelled", t0, t_31m),
            job("integration-radio", "cancelled", t0, t_31m),
        ],
        203: [
            job("integration-uart", "success", t0, t_2m),
            job("integration-radio", "cancelled", t0, t_2m),
        ],
        204: [
            job("integration-uart", "cancelled", t0, t_2m),
            job("integration-radio", "cancelled", t0, t_2m),
        ],
        205: [
            job("integration-uart", "cancelled"),
            job("integration-radio", "cancelled"),
        ],
        206: [
            job("integration-uart", "success", t0, t_2m),
            job("integration-radio", "skipped"),
        ],
        207: [
            job("integration-uart", "cancelled", t0, t_31m),
            job("integration-radio", "failure", t0, t_2m),
        ],
    }
    runs = build_bench_runs(
        workflow_runs,
        [],
        {},
        jobs_for_run=lambda rid: jobs[rid],
        is_ancestor=lambda _s, _h: False,
        pulls_for_run=lambda _r: (),
    )
    assert [(r.id, r.passed) for r in runs] == [
        (201, False),
        (202, False),
        (207, False),
    ]


def test_gh_api_fails_fast_on_404_and_422_without_sleeping(monkeypatch):
    calls = []
    sleeps = []

    def fake_run(cmd, **_kwargs):
        calls.append(cmd)
        raise subprocess.CalledProcessError(
            1, cmd, output="", stderr="gh: Not Found (HTTP 404)\n"
        )

    monkeypatch.setattr(subprocess, "run", fake_run)
    monkeypatch.setattr(agent_metrics.time, "sleep", lambda s: sleeps.append(s))

    with pytest.raises(GitHubAPIError) as exc:
        _gh_api("repos/o/r/compare/a...b")
    assert exc.value.status == 404
    assert len(calls) == 1
    assert sleeps == []

    # JSON-only 422 on stdout also fails fast.
    calls.clear()

    def fake_422(cmd, **_kwargs):
        calls.append(cmd)
        raise subprocess.CalledProcessError(
            1, cmd, output='{"message": "No commit found", "status": "422"}', stderr=""
        )

    monkeypatch.setattr(subprocess, "run", fake_422)
    with pytest.raises(GitHubAPIError) as exc:
        _gh_api("repos/o/r/commits/deadbeef/pulls")
    assert exc.value.status == 422
    assert len(calls) == 1
    assert sleeps == []

    # Transient 502 retries and succeeds.
    attempts = {"n": 0}

    def fake_502_then_ok(cmd, **_kwargs):
        attempts["n"] += 1
        if attempts["n"] == 1:
            raise subprocess.CalledProcessError(
                1, cmd, output="", stderr="gh: Bad Gateway (HTTP 502)\n"
            )
        return subprocess.CompletedProcess(cmd, 0, stdout='{"ok": true}', stderr="")

    monkeypatch.setattr(subprocess, "run", fake_502_then_ok)
    assert _gh_api("repos/o/r/pulls/1") == {"ok": True}
    assert attempts["n"] == 2
    assert sleeps == [10]


def test_check_skips_malformed_bench_record_without_crashing(monkeypatch):
    responses = {
        "repos/o/r/pulls/13": {
            "number": 13,
            "title": "Fix bug",
            "created_at": "2026-12-24T09:00:00Z",
            "merged_at": None,
            "body": "",
            "base": {"ref": "batch/wave-1"},
            "merge_commit_sha": None,
        },
        "repos/o/r/pulls/13/reviews?per_page=100": [
            {
                "submitted_at": "2026-12-24T09:10:00Z",
                "commit_id": "abcdef1234567",
                "body": ROUND_2,
            }
        ],
        "repos/o/r/issues/13/comments?per_page=100": [
            {
                "created_at": "2026-12-24T09:15:00Z",
                "body": '<!-- agent-bench {"run": null, "cause": "pr"} -->',
            }
        ],
    }
    monkeypatch.setattr(agent_metrics, "gh_get", lambda path, key=None: responses[path])
    args = type("Args", (), {"repo": "o/r", "pr": 13, "base_prefix": "batch/"})()
    assert check(args) == 0


def test_gh_get_paginates_wrapped_keys(monkeypatch):
    pages = {
        "repos/o/r/actions/runs?per_page=100&page=1": {
            "workflow_runs": [{"id": i} for i in range(100)]
        },
        "repos/o/r/actions/runs?per_page=100&page=2": {"workflow_runs": [{"id": 100}]},
    }
    monkeypatch.setattr(agent_metrics, "_gh_api", lambda path: pages[path])
    items = gh_get("repos/o/r/actions/runs?per_page=100", key="workflow_runs")
    assert len(items) == 101
    assert items[-1] == {"id": 100}


def test_collect_bench_handles_404_422_deleted_branch_direct_main_and_url_encoding(
    monkeypatch,
):
    direct_main = pull(
        5,
        [],
        merged="2026-12-20T08:00:00Z",
        base="main",
        merge_commit="1111111a",
    )
    deleted_batch_fix = pull(
        6,
        [],
        merged="2026-12-21T08:00:00Z",
        base="batch/wave-deleted",
        merge_commit="2222222b",
    )
    special_batch_fix = pull(
        7,
        [],
        merged="2026-12-22T08:00:00Z",
        base="batch/wave#1+fix",
        merge_commit="3333333c",
    )
    pulls = [direct_main, deleted_batch_fix, special_batch_fix]

    seen_paths = []

    def fake_gh_api(path):
        seen_paths.append(path)
        if path.startswith("repos/o/r/actions/workflows/bench.yaml/runs"):
            return {
                "workflow_runs": [
                    {
                        "id": 10,
                        "event": "pull_request",
                        "head_branch": "fix/force-pushed",
                        "head_sha": "deadbeef",
                        "created_at": "2026-12-22T09:00:00Z",
                        "conclusion": "failure",
                        "pull_requests": [{"number": 42}],
                    },
                    {
                        "id": 12,
                        "event": "pull_request",
                        "head_branch": "fix/dangling",
                        "head_sha": "feedface",
                        "created_at": "2026-12-22T09:30:00Z",
                        "conclusion": "success",
                        "pull_requests": [{"number": 43}],
                    },
                    {
                        "id": 11,
                        "event": "pull_request",
                        "head_branch": "batch/wave#1+fix",
                        "head_sha": "gcdhead",
                        "created_at": "2026-12-22T10:00:00Z",
                        "conclusion": "success",
                        "pull_requests": [],
                    },
                ]
            }
        if path.startswith("repos/o/r/branches"):
            return [{"name": "main"}, {"name": "batch/wave#1+fix"}]
        if path.startswith("repos/o/r/commits?"):
            if "sha=main" in path:
                return [
                    {
                        "sha": "rev_main",
                        "commit": {"message": "This reverts commit 1111111a"},
                    }
                ]
            if "sha=deleted_head_sha" in path:
                return [
                    {
                        "sha": "rev_deleted",
                        "commit": {"message": "This reverts commit 2222222b"},
                    }
                ]
            if "sha=batch%2Fwave%231%2Bfix" in path:
                return []
            raise AssertionError(f"unexpected commits path: {path}")
        if path.startswith("repos/o/r/actions/runs/"):
            return {"jobs": [job("integration-uart", "success")]}
        if path == "repos/o/r/commits/deadbeef/pulls":
            raise GitHubAPIError(path, 422, "No commit found for SHA")
        if path == "repos/o/r/commits/feedface/pulls":
            return []
        if path == "repos/o/r/compare/3333333c...gcdhead":
            raise GitHubAPIError(path, 404, "Not Found")
        raise AssertionError(f"unexpected path: {path}")

    monkeypatch.setattr(agent_metrics, "_gh_api", fake_gh_api)
    runs, reverts = collect_bench(
        "o/r", pulls, branch_heads={"batch/wave-deleted": ["deleted_head_sha"]}
    )
    # collect_bench must not mutate pulls.
    assert direct_main.reverted_by == []
    assert deleted_batch_fix.reverted_by == []
    assert reverts == {5: ("rev_main",), 6: ("rev_deleted",)}
    assert [(r.id, r.passed, r.prs) for r in runs] == [
        (10, False, (42,)),
        (12, True, (43,)),
        (11, True, ()),
    ]
    assert any("sha=batch%2Fwave%231%2Bfix" in p for p in seen_paths)

    attach_bench(pulls, runs, reverts=reverts)
    assert direct_main.reverted_by == ["rev_main"]
    assert deleted_batch_fix.reverted_by == ["rev_deleted"]


def test_render_markdown_hides_bench_outcome_for_unmerged_prs():
    merged_pr = pull(17, build_rounds(records(ROUND_2)))
    open_pr = pull(32, build_rounds(records(ROUND_1)), merged=None)
    runs = attach_bench(
        [merged_pr, open_pr],
        [BenchRun(2, "2026-12-24T09:43:13Z", "batch", "batch/w1", True, (17,))],
    )
    pulls = [merged_pr, open_pr]
    summary = summarize(pulls) | {"bench": summarize_bench(pulls, runs)}
    md = render_markdown(summary, pulls)
    assert "Bench runs that reached a board: 1" in md
    assert "| #17 | (PR open, marker) | 1 | 1 | 1.08 | passed | - |" in md
    assert "| #32 | (PR open, marker) | 1 | - | - | - | - |" in md

    md_no_bench = render_markdown(summarize(pulls), pulls)
    assert "| Bench |" not in md_no_bench

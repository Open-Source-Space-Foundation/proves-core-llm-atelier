#!/usr/bin/env python3
"""Measure the agent fix loop from GitHub: ticket-to-merge time, review rounds, findings per round, bench results.

Times, commits and round order come from GitHub. Each review round adds one ledger
comment for what GitHub cannot know (docs/agents/review-record.md):

    <!-- agent-review
    {"findings": [{"id": "B1", "severity": "blocking", "category": "bug"}],
     "resolved": {"N1": "rejected"}}
    -->

Usage:
    python3 tools/agent_metrics.py report [--repo OWNER/NAME] [--json out.json] [--markdown out.md]
    python3 tools/agent_metrics.py check PR_NUMBER [--repo OWNER/NAME] [--base-prefix batch/]

Bench (hardware-in-the-loop) results come from the bench workflow's job results
and from revert commits. A failed bench run gets its cause from an agent-bench
record (docs/agents/review-record.md).

Needs the gh CLI signed in. Uses only REST calls.
"""

from __future__ import annotations

import argparse
import json
import re
import statistics
import subprocess
import sys
import time
from collections.abc import Callable
from dataclasses import asdict, dataclass, field, replace
from datetime import datetime
from urllib.parse import urlencode

DEFAULT_REPO = "open-source-space-foundation/proves-core-llm-atelier"

SEVERITIES = ("blocking", "non-blocking")
OUTCOMES = ("fixed", "rejected", "deferred")
CATEGORIES = ("bug", "test-gap", "safety", "design", "ci", "docs", "style")
LEGACY_CATEGORY = "unclassified"

REVIEW_MARKER = re.compile(r"<!--\s*agent-review\s*(\{.*?\})\s*-->", re.DOTALL)
COST_MARKER = re.compile(r"<!--\s*agent-cost\s*(\{.*?\})\s*-->", re.DOTALL)
COST_ROLES = ("fixer", "reviewer", "other")
TICKET_MARKER = re.compile(r"<!--\s*agent-ticket\s*(\{.*?\})\s*-->", re.DOTALL)
# Reviews written before the marker existed open with this line, e.g. PR 8.
LEGACY_VERDICT = re.compile(
    r"\AVERDICT:[^\n]*?(?:\((\d+) blocking(?:, (\d+) non-blocking)?\))?\s*$",
    re.MULTILINE,
)
BENCH_MARKER = re.compile(r"<!--\s*agent-bench\s*(\{.*?\})\s*-->", re.DOTALL)
# pr: the PR's own code or test. older-bug: a defect the PR did not add.
# bench-fault: the bench, runner or network. unproven: no cause shown yet.
BENCH_CAUSES = ("pr", "older-bug", "bench-fault", "unproven")
BENCH_WORKFLOW = "bench.yaml"
# The jobs that flash and test a board. The build job does not touch one.
BOARD_JOBS = ("integration-uart", "integration-radio")
# Matches .github/workflows/bench.yaml timeout-minutes: 30.
BOARD_JOB_TIMEOUT_SECONDS = 30 * 60
REVERTS = re.compile(r"This reverts commit ([0-9a-f]{7,40})", re.IGNORECASE)
_HTTP_STATUS = re.compile(r"\(HTTP (\d{3})\)")
CLOSES_ISSUE = re.compile(
    r"\b(?:close[sd]?|fix(?:e[sd])?|resolve[sd]?)\s+#(\d+)\b", re.IGNORECASE
)


@dataclass(frozen=True)
class Finding:
    """One issue a reviewer raised in one round."""

    severity: str
    category: str
    id: str = ""


@dataclass(frozen=True)
class Round:
    """One review round: a review record left on the PR, in time order."""

    number: int
    at: str
    commit: str
    findings: tuple[Finding, ...]
    resolved: tuple[tuple[str, str], ...] = ()

    @property
    def blocking(self) -> int:
        """Count of findings that block the merge."""
        return sum(f.severity == "blocking" for f in self.findings)


@dataclass(frozen=True)
class BenchRun:
    """One bench workflow run in which a board job ran to a result."""

    id: int
    at: str
    kind: str  # "label" (one PR), "batch" (a batch branch), "main" (a push to main)
    branch: str
    passed: bool
    prs: tuple[int, ...]  # PRs whose change was on the board
    causes: tuple[str, ...] = ()  # from agent-bench records; empty means untriaged


@dataclass
class PullMetrics:
    """The loop's numbers for one PR."""

    number: int
    title: str
    created_at: str
    merged_at: str | None
    ticket: str
    ticket_opened_at: str
    ticket_source: str  # "issue", "marker", or "pr" (no ticket found: PR open time is a lower bound)
    rounds: list[Round] = field(default_factory=list)
    # Latest list-price estimate per agent session, from agent-cost records.
    session_usd: dict[str, float] = field(default_factory=dict)
    session_role: dict[str, str] = field(default_factory=dict)
    session_at: dict[str, str] = field(default_factory=dict)
    base: str = ""
    merge_commit: str = ""
    reverted_by: list[str] = field(
        default_factory=list
    )  # shas of commits that reverted the merge
    # Bench run id -> sorted causes, from agent-bench records posted on this PR.
    bench_records: dict[int, list[str]] = field(default_factory=dict)
    bench_passed: list[int] = field(default_factory=list)

    @property
    def bench_outcome(self) -> str:
        """reverted, bench-caught (a bench failure was its fault), passed, or pending."""
        if self.reverted_by:
            return "reverted"
        if any("pr" in cs for cs in self.bench_records.values()):
            return "bench-caught"
        return "passed" if self.bench_passed else "pending"

    @property
    def cost_usd(self) -> float | None:
        """Estimated cost of every agent session that worked on the PR."""
        return round(sum(self.session_usd.values()), 2) if self.session_usd else None

    @property
    def rounds_to_pass(self) -> int | None:
        """Round number of the first review with no blocking findings."""
        return next((r.number for r in self.rounds if r.blocking == 0), None)

    @property
    def ticket_to_merge_h(self) -> float | None:
        """Hours from ticket creation to merge."""
        return _hours(self.ticket_opened_at, self.merged_at)

    @property
    def pr_to_merge_h(self) -> float | None:
        """Hours from PR open to merge."""
        return _hours(self.created_at, self.merged_at)


def _parse_time(stamp: str) -> datetime:
    return datetime.fromisoformat(stamp.replace("Z", "+00:00"))


def _hours(start: str | None, end: str | None) -> float | None:
    if not start or not end:
        return None
    return round((_parse_time(end) - _parse_time(start)).total_seconds() / 3600, 2)


def parse_record(
    body: str,
) -> tuple[tuple[Finding, ...], tuple[tuple[str, str], ...]] | None:
    """Return (findings, resolved) from a review body, or None when it is not a review record.

    Raises ValueError for a marker that breaks the format, so a bad record fails loudly
    instead of vanishing from the numbers.
    """
    marker = REVIEW_MARKER.search(body or "")
    if marker:
        raw = json.loads(marker.group(1))
        findings = []
        for item in raw.get("findings", []):
            if item.get("severity") not in SEVERITIES:
                raise ValueError(f"severity must be one of {SEVERITIES}: {item}")
            if item.get("category") not in CATEGORIES:
                raise ValueError(f"category must be one of {CATEGORIES}: {item}")
            findings.append(
                Finding(item["severity"], item["category"], str(item.get("id", "")))
            )
        resolved = raw.get("resolved", {})
        for finding_id, outcome in resolved.items():
            if outcome not in OUTCOMES:
                raise ValueError(f"outcome must be one of {OUTCOMES}: {finding_id}")
        return tuple(findings), tuple(sorted(resolved.items()))
    legacy = LEGACY_VERDICT.search((body or "").lstrip())
    if legacy:
        blocking = int(legacy.group(1) or 0)
        non_blocking = int(legacy.group(2) or 0)
        findings = [Finding("blocking", LEGACY_CATEGORY)] * blocking + [
            Finding("non-blocking", LEGACY_CATEGORY)
        ] * non_blocking
        return tuple(findings), ()
    return None


def build_rounds(records: list[dict]) -> list[Round]:
    """Number the review records on one PR by time. Each record is {at, commit, body}."""
    rounds = []
    for record in sorted(records, key=lambda r: r["at"]):
        parsed = parse_record(record["body"])
        if parsed is not None:
            rounds.append(
                Round(len(rounds) + 1, record["at"], record["commit"], *parsed)
            )
    return rounds


def _parse_cost_json(payload: str) -> tuple[str, str, float]:
    raw = json.loads(payload)
    if not isinstance(raw, dict):
        raise ValueError(f"agent-cost record must be a JSON object: {raw}")
    if raw.get("role") not in COST_ROLES:
        raise ValueError(f"role must be one of {COST_ROLES}: {raw}")
    usd = raw.get("usd")
    if isinstance(usd, bool) or not isinstance(usd, (int, float)):
        raise ValueError(f"usd must be a number: {raw}")
    return str(raw["session"]), raw["role"], float(usd)


def parse_cost(body: str) -> tuple[str, str, float] | None:
    """Return (session, role, usd) from an agent-cost record, or None when there is none."""
    marker = COST_MARKER.search(body or "")
    return _parse_cost_json(marker.group(1)) if marker else None


def _iter_markers(
    records: list[dict],
    pattern: re.Pattern[str],
    parser: Callable[[str], object],
    label: str,
    pr_number: int,
):
    """Yield (record, parsed) for every valid marker across records in time order."""
    for record in sorted(records, key=lambda r: r["at"]):
        for match in pattern.finditer(record["body"] or ""):
            try:
                yield record, parser(match.group(1))
            except (ValueError, KeyError, TypeError, json.JSONDecodeError) as err:
                # Cost and bench records are posted after the fact and gate nothing.
                print(
                    f"::warning::PR #{pr_number}: skipped {label} record: {err}",
                    file=sys.stderr,
                )


def apply_costs(pull: PullMetrics, records: list[dict]) -> None:
    """Keep the latest cost record of each session on the PR."""
    for record, (session, role, usd) in _iter_markers(
        records, COST_MARKER, _parse_cost_json, "agent-cost", pull.number
    ):
        pull.session_usd[session] = usd
        pull.session_role[session] = role
        pull.session_at[session] = record["at"]


def split_shared_sessions(pulls: list[PullMetrics]) -> None:
    """Turn cumulative session costs into per-PR costs.

    A session's cost only grows. When one session worked on several PRs, each
    PR's record holds the running total when it was posted, so a PR is charged
    the increase since the session's previous record on an earlier PR.
    """
    by_session: dict[str, list[tuple[str, PullMetrics]]] = {}
    for p in pulls:
        for session, at in p.session_at.items():
            by_session.setdefault(session, []).append((at, p))
    for session, entries in by_session.items():
        previous = 0.0
        for _, p in sorted(entries, key=lambda e: e[0]):
            cumulative = p.session_usd[session]
            p.session_usd[session] = round(max(cumulative - previous, 0.0), 2)
            previous = max(previous, cumulative)


def _parse_bench_json(payload: str) -> tuple[int, str]:
    raw = json.loads(payload)
    if not isinstance(raw, dict):
        raise ValueError(f"agent-bench record must be a JSON object: {raw}")
    if raw.get("cause") not in BENCH_CAUSES:
        raise ValueError(f"cause must be one of {BENCH_CAUSES}: {raw}")
    run = raw.get("run")
    if isinstance(run, bool) or not isinstance(run, int) or run <= 0:
        raise ValueError(f"run must be a positive integer: {raw}")
    return run, raw["cause"]


def parse_bench(body: str) -> tuple[int, str] | None:
    """Return (run id, cause) from an agent-bench record, or None when there is none."""
    marker = BENCH_MARKER.search(body or "")
    return _parse_bench_json(marker.group(1)) if marker else None


def apply_bench_records(pull: PullMetrics, records: list[dict]) -> None:
    """Record failure causes per bench run on the PR; concrete causes supersede unproven."""
    for _, (run_id, cause) in _iter_markers(
        records, BENCH_MARKER, _parse_bench_json, "agent-bench", pull.number
    ):
        causes = set(pull.bench_records.get(run_id, ()))
        causes.add(cause)
        if len(causes) > 1:
            causes.discard("unproven")
        pull.bench_records[run_id] = sorted(causes)


def _job_timed_out(job: dict) -> bool:
    """True when a job hit a timeout (reported as timed_out or a >=30m cancelled job)."""
    conclusion = job.get("conclusion")
    if conclusion == "timed_out":
        return True
    if conclusion != "cancelled":
        return False
    started = job.get("started_at")
    completed = job.get("completed_at")
    if not isinstance(started, str) or not isinstance(completed, str):
        return False
    try:
        return (
            _parse_time(completed) - _parse_time(started)
        ).total_seconds() >= BOARD_JOB_TIMEOUT_SECONDS
    except (ValueError, TypeError):
        return False


def board_result(jobs: list[dict]) -> bool | None:
    """True if every non-skipped board job passed, False if any failed or timed out, None if none finished.

    A job that was skipped never reached a board, and GitHub shows a run whose
    jobs all skipped as green, so it must not count as a pass. GitHub reports
    jobs that hit timeout-minutes as cancelled, so cancelled board jobs whose
    elapsed time reached BOARD_JOB_TIMEOUT_SECONDS count as False while shorter
    cancellations (manual cancel or concurrency supersede) return None.
    """
    board = [
        j
        for j in jobs
        if j.get("name") in BOARD_JOBS and j.get("conclusion") != "skipped"
    ]
    if any(
        _job_timed_out(j) or j.get("conclusion") not in ("success", "cancelled")
        for j in board
    ):
        return False
    if any(j.get("conclusion") == "cancelled" for j in board):
        return None
    return True if board else None


def run_kind(run: dict) -> str | None:
    """Classify a bench run by what it tested, or None for a probe on a scratch branch."""
    branch = run.get("head_branch") or ""
    if branch.startswith("scratch/"):
        return None
    if branch.startswith("batch/"):
        return "batch"
    if branch == "main" and run.get("event") in ("push", "workflow_dispatch"):
        return "main"
    if run.get("event") == "pull_request":
        return "label"
    return None


def find_reverts(
    commits: list[dict], merge_commits: dict[str, int]
) -> dict[int, tuple[str, ...]]:
    """Map each PR whose merge commit was reverted to all reverting commit shas."""
    normalized = [(sha.lower(), number) for sha, number in merge_commits.items() if sha]
    reverted: dict[int, list[str]] = {}
    for c in commits:
        # git writes the full sha; a hand-edited message may shorten or upcase it.
        for short in REVERTS.findall(c["commit"]["message"]):
            short_lower = short.lower()
            for sha, number in normalized:
                if sha.startswith(short_lower):
                    shas = reverted.setdefault(number, [])
                    if c["sha"] not in shas:
                        shas.append(c["sha"])
    return {number: tuple(shas) for number, shas in reverted.items()}


def attribute_batch_prs(
    branch: str,
    head: str,
    created_at: str,
    pulls: list[PullMetrics],
    reverts: dict[int, tuple[str, ...]],
    is_ancestor: Callable[[str, str], bool],
) -> tuple[int, ...]:
    """Return merged PRs targeting this batch branch that were on the board at head."""
    if not head:
        return ()
    prs = []
    for p in pulls:
        if p.base != branch or not p.merged_at or not p.merge_commit:
            continue
        if p.merge_commit != head and p.merged_at > created_at:
            continue
        if not is_ancestor(p.merge_commit, head):
            continue
        if any(is_ancestor(r, head) for r in reverts.get(p.number, ())):
            continue
        prs.append(p.number)
    return tuple(prs)


def build_bench_runs(
    workflow_runs: list[dict],
    pulls: list[PullMetrics],
    reverts: dict[int, tuple[str, ...]],
    jobs_for_run: Callable[[int], list[dict]],
    is_ancestor: Callable[[str, str], bool],
    pulls_for_run: Callable[[dict], tuple[int, ...]],
) -> list[BenchRun]:
    """Filter and deduplicate workflow runs into board BenchRuns with attributed PRs."""
    runs: dict[int, BenchRun] = {}
    for run in workflow_runs:
        kind = run_kind(run)
        conclusion = run.get("conclusion")
        # A run that starts while paging shifts the pages, so one can repeat.
        if (
            run["id"] in runs
            or kind is None
            or conclusion not in ("success", "failure", "timed_out", "cancelled")
        ):
            continue
        passed = board_result(jobs_for_run(run["id"]))
        if passed is None:
            continue
        if conclusion == "cancelled":
            if passed:
                continue
        elif passed and conclusion != "success":
            passed = False
        head = run.get("head_sha") or ""
        branch = run.get("head_branch") or ""
        if kind == "batch":
            prs = attribute_batch_prs(
                branch, head, run["created_at"], pulls, reverts, is_ancestor
            )
        else:
            prs = pulls_for_run(run)
        runs[run["id"]] = BenchRun(
            run["id"], run["created_at"], kind, branch, passed, prs
        )
    return sorted(runs.values(), key=lambda r: r.at)


def attach_bench(
    pulls: list[PullMetrics],
    runs: list[BenchRun],
    reverts: dict[int, tuple[str, ...]] | None = None,
) -> list[BenchRun]:
    """Attach bench results to PRs idempotently and failure causes to failed runs."""
    causes: dict[int, set[str]] = {}
    for p in pulls:
        for run_id, pr_causes in p.bench_records.items():
            causes.setdefault(run_id, set()).update(pr_causes)

    passed_by_pr: dict[int, list[int]] = {}
    for run in runs:
        if run.passed:
            for n in run.prs:
                passed_by_pr.setdefault(n, []).append(run.id)

    for p in pulls:
        if reverts is not None:
            p.reverted_by = list(reverts.get(p.number, ()))
        p.bench_passed = list(dict.fromkeys(passed_by_pr.get(p.number, ())))

    attached = []
    for run in runs:
        if run.passed:
            run_causes: tuple[str, ...] = ()
        else:
            raw_causes = set(causes.get(run.id, ()))
            if len(raw_causes) > 1:
                raw_causes.discard("unproven")
            run_causes = tuple(sorted(raw_causes))
        attached.append(replace(run, causes=run_causes))
    return attached


def summarize_bench(pulls: list[PullMetrics], runs: list[BenchRun]) -> dict:
    """Board runs by kind and failure cause, and each reviewed PR's bench outcome."""
    by_kind: dict[str, dict[str, int]] = {}
    failure_causes: dict[str, int] = {}
    for run in runs:
        slot = by_kind.setdefault(run.kind, {"passed": 0, "failed": 0})
        slot["passed" if run.passed else "failed"] += 1
        if not run.passed:
            for cause in run.causes or ("untriaged",):
                failure_causes[cause] = failure_causes.get(cause, 0) + 1
    outcomes: dict[str, int] = {}
    for p in pulls:
        if p.rounds and p.merged_at:
            outcomes[p.bench_outcome] = outcomes.get(p.bench_outcome, 0) + 1
    return {
        "board_runs": len(runs),
        "board_runs_by_kind": by_kind,
        "failed_runs_by_cause": failure_causes,
        "merged_reviewed_prs_by_bench_outcome": outcomes,
    }


def find_ticket(pr_body: str) -> tuple[str, int | None, str | None]:
    """Name the PR's ticket: a closed issue number, or an agent-ticket marker's id and open time."""
    marker = TICKET_MARKER.search(pr_body or "")
    if marker:
        raw = json.loads(marker.group(1))
        return str(raw["id"]), None, raw["opened"]
    issue = CLOSES_ISSUE.search(pr_body or "")
    if issue:
        return f"#{issue.group(1)}", int(issue.group(1)), None
    return "", None, None


def summarize(pulls: list[PullMetrics]) -> dict:
    """Aggregate the per-PR numbers. Only PRs with at least one review round count."""
    reviewed = [p for p in pulls if p.rounds]
    merged = [p for p in reviewed if p.merged_at]
    passed_by = {}
    for n in (1, 2, 3):
        hits = sum(1 for p in merged if len(p.rounds) <= n)
        passed_by[f"round_{n}"] = round(100 * hits / len(merged), 1) if merged else None
    per_round: dict[int, dict] = {}
    for p in reviewed:
        raised_in = {f.id: r.number for r in p.rounds for f in r.findings if f.id}
        for r in p.rounds:
            slot = per_round.setdefault(
                r.number,
                {"reviews": 0, "severity": {}, "category": {}, "outcome": {}},
            )
            slot["reviews"] += 1
            for f in r.findings:
                slot["severity"][f.severity] = slot["severity"].get(f.severity, 0) + 1
                slot["category"][f.category] = slot["category"].get(f.category, 0) + 1
            # An outcome counts against the round that raised the finding.
            for finding_id, outcome in r.resolved:
                origin = per_round.get(raised_in.get(finding_id, 0))
                if origin is not None:
                    origin["outcome"][outcome] = origin["outcome"].get(outcome, 0) + 1

    def median(values):
        values = [v for v in values if v is not None]
        return round(statistics.median(values), 2) if values else None

    return {
        "reviewed_prs": len(reviewed),
        "merged_reviewed_prs": len(merged),
        "merged_after_at_most_n_rounds_pct": passed_by,
        "median_ticket_to_merge_h": median(p.ticket_to_merge_h for p in merged),
        "median_pr_to_merge_h": median(p.pr_to_merge_h for p in merged),
        "costed_prs": sum(1 for p in reviewed if p.cost_usd is not None),
        "median_cost_usd": median(p.cost_usd for p in reviewed),
        "cost_usd_by_role": _cost_by_role(reviewed),
        "findings_by_round": {str(k): v for k, v in sorted(per_round.items())},
    }


def _cost_by_role(pulls: list[PullMetrics]) -> dict[str, float]:
    totals: dict[str, float] = {}
    for p in pulls:
        for session, usd in p.session_usd.items():
            role = p.session_role[session]
            totals[role] = round(totals.get(role, 0) + usd, 2)
    return totals


def _fmt_counts(counts: dict[str, int]) -> str:
    return ", ".join(f"{k} {v}" for k, v in sorted(counts.items()))


def render_markdown(summary: dict, pulls: list[PullMetrics]) -> str:
    """Render the summary as a Markdown report for a job summary or a PR comment."""
    pct = summary["merged_after_at_most_n_rounds_pct"]
    lines = [
        "# Agent loop metrics",
        "",
        f"Reviewed PRs: {summary['reviewed_prs']} ({summary['merged_reviewed_prs']} merged)",
        f"Median ticket to merge: {summary['median_ticket_to_merge_h']} h. "
        f"Median PR open to merge: {summary['median_pr_to_merge_h']} h.",
        f"Median agent cost per PR: ${summary['median_cost_usd']} "
        f"({summary['costed_prs']} PRs with cost records; list-price estimate).",
        "",
        "| Merged after | <=1 round | <=2 rounds | <=3 rounds |",
        "|---|---|---|---|",
        f"| % of merged PRs | {pct['round_1']} | {pct['round_2']} | {pct['round_3']} |",
        "",
        "| Round | Reviews | Blocking | Non-blocking | By category | Outcome |",
        "|---|---|---|---|---|---|",
    ]
    for n, slot in summary["findings_by_round"].items():
        cats = _fmt_counts(slot["category"])
        outs = _fmt_counts(slot["outcome"])
        lines.append(
            f"| {n} | {slot['reviews']} | {slot['severity'].get('blocking', 0)} "
            f"| {slot['severity'].get('non-blocking', 0)} | {cats or '-'} | {outs or '-'} |"
        )
    bench = summary.get("bench")
    if bench:
        kinds = ", ".join(
            f"{k} {v['passed']} passed / {v['failed']} failed"
            for k, v in sorted(bench["board_runs_by_kind"].items())
        )
        causes = _fmt_counts(bench["failed_runs_by_cause"])
        outcomes = _fmt_counts(bench["merged_reviewed_prs_by_bench_outcome"])
        lines += [
            "",
            f"Bench runs that reached a board: {bench['board_runs']} ({kinds or 'none'}).",
            f"Failed runs by cause: {causes or 'none'}.",
            f"Merged PRs by bench outcome: {outcomes or 'none'}.",
        ]
    if bench:
        lines += [
            "",
            "| PR | Ticket | Rounds | First clean round | Ticket to merge (h) | Bench | Cost (USD) |",
            "|---|---|---|---|---|---|---|",
        ]
    else:
        lines += [
            "",
            "| PR | Ticket | Rounds | First clean round | Ticket to merge (h) | Cost (USD) |",
            "|---|---|---|---|---|---|",
        ]
    for p in pulls:
        if p.rounds:
            ticket = p.ticket or f"(PR open, {p.ticket_source})"
            ttm = p.ticket_to_merge_h if p.ticket_to_merge_h is not None else "-"
            cost = p.cost_usd if p.cost_usd is not None else "-"
            if bench:
                outcome = p.bench_outcome if p.merged_at else "-"
                lines.append(
                    f"| #{p.number} | {ticket} | {len(p.rounds)} | {p.rounds_to_pass or '-'} "
                    f"| {ttm} | {outcome} | {cost} |"
                )
            else:
                lines.append(
                    f"| #{p.number} | {ticket} | {len(p.rounds)} | {p.rounds_to_pass or '-'} "
                    f"| {ttm} | {cost} |"
                )
    return "\n".join(lines) + "\n"


class GitHubAPIError(RuntimeError):
    """Error from gh api with the parsed HTTP status code when available."""

    def __init__(self, path: str, status: int | None, detail: str):
        super().__init__(f"gh api {path} failed ({status or 'unknown'}): {detail}")
        self.path = path
        self.status = status
        self.detail = detail


def _parse_gh_status(stdout: str, stderr: str) -> int | None:
    match = _HTTP_STATUS.search(stderr or "")
    if match:
        return int(match.group(1))
    try:
        payload = json.loads(stdout or "")
    except json.JSONDecodeError:
        return None
    if isinstance(payload, dict) and payload.get("status") is not None:
        try:
            return int(payload["status"])
        except (TypeError, ValueError):
            return None
    return None


def _gh_api(path: str) -> list | dict:
    """Run one gh api GET, retrying transient failures but failing fast on 404/422."""
    for attempt in range(3):
        try:
            result = subprocess.run(
                ["gh", "api", path],
                capture_output=True,
                text=True,
                check=True,
            )
            return json.loads(result.stdout)
        except subprocess.CalledProcessError as err:
            status = _parse_gh_status(err.stdout or "", err.stderr or "")
            detail = (err.stderr or err.stdout or str(err)).strip()
            if status in (404, 422) or attempt == 2:
                raise GitHubAPIError(path, status, detail) from err
            time.sleep(10 * (attempt + 1))
    raise AssertionError("unreachable")


def gh_get(path: str, key: str | None = None) -> list | dict:
    """GET a REST path with the gh CLI, paging list results by hand."""
    if "per_page" not in path:
        payload = _gh_api(path)
        return payload[key] if key else payload
    items, page = [], 1
    while True:
        payload = _gh_api(f"{path}&page={page}")
        batch = payload[key] if key else payload
        items += batch
        if len(batch) < 100:
            return items
        page += 1


def collect_pull(repo: str, pr: dict) -> PullMetrics:
    """Build one PR's metrics from its REST object, reviews and comments."""
    n = pr["number"]
    reviews = gh_get(f"repos/{repo}/pulls/{n}/reviews?per_page=100")
    comments = gh_get(f"repos/{repo}/issues/{n}/comments?per_page=100")
    records = sorted(
        [
            {"at": r["submitted_at"], "commit": r["commit_id"][:7], "body": r["body"]}
            for r in reviews
            if r.get("submitted_at")
        ]
        + [{"at": c["created_at"], "commit": "", "body": c["body"]} for c in comments],
        key=lambda r: r["at"],
    )
    ticket, issue, opened = find_ticket(pr["body"])
    source = "marker" if opened else "pr"
    if issue is not None:
        opened = gh_get(f"repos/{repo}/issues/{issue}")["created_at"]
        source = "issue"
    pull = PullMetrics(
        number=n,
        title=pr["title"],
        created_at=pr["created_at"],
        merged_at=pr["merged_at"],
        ticket=ticket,
        ticket_opened_at=opened or pr["created_at"],
        ticket_source=source,
        rounds=build_rounds(records),
        base=pr["base"]["ref"],
        merge_commit=pr.get("merge_commit_sha") or "",
    )
    apply_costs(pull, records)
    apply_bench_records(pull, records)
    return pull


def _commit_pulls(repo: str, run: dict) -> tuple[int, ...]:
    """Return PR numbers associated with a non-batch bench run's head commit."""
    head = run.get("head_sha") or ""
    fallback = tuple(p["number"] for p in run.get("pull_requests") or ())
    if not head:
        return fallback
    try:
        found = tuple(q["number"] for q in gh_get(f"repos/{repo}/commits/{head}/pulls"))
    except GitHubAPIError as err:
        if err.status in (404, 422):
            print(
                f"::warning::bench run {run['id']}: commit {head[:7]} unavailable ({err.status}); using run pull_requests",
                file=sys.stderr,
            )
            return fallback
        raise
    return found or fallback


def collect_bench(
    repo: str,
    pulls: list[PullMetrics],
    branch_heads: dict[str, list[str]] | None = None,
) -> tuple[list[BenchRun], dict[int, tuple[str, ...]]]:
    """Fetch bench runs and revert commits without mutating pulls."""
    workflow_runs = gh_get(
        f"repos/{repo}/actions/workflows/{BENCH_WORKFLOW}/runs?per_page=100",
        key="workflow_runs",
    )

    merged = [p for p in pulls if p.merged_at and p.merge_commit]
    reverts: dict[int, tuple[str, ...]] = {}
    if merged:
        live = {b["name"] for b in gh_get(f"repos/{repo}/branches?per_page=100")}
        batch_branches = sorted({p.base for p in merged if p.base.startswith("batch/")})
        refs_since: list[tuple[str, str]] = []
        if "main" in live:
            refs_since.append(("main", min(p.merged_at for p in merged)))
        run_heads_by_branch: dict[str, list[str]] = {}
        for run in workflow_runs:
            b = run.get("head_branch") or ""
            sha = run.get("head_sha") or ""
            if b.startswith("batch/") and sha:
                run_heads_by_branch.setdefault(b, []).append(sha)
        for branch in batch_branches:
            since = min(p.merged_at for p in merged if p.base == branch)
            if branch in live:
                refs_since.append((branch, since))
            else:
                # Batch branch was deleted (e.g. after squash-merge): scan known head shas.
                fallback_shas = list(
                    dict.fromkeys(
                        (branch_heads or {}).get(branch, [])
                        + run_heads_by_branch.get(branch, [])[:1]
                    )
                )
                for sha in fallback_shas:
                    refs_since.append((sha, since))

        seen_commits: set[str] = set()
        commits: list[dict] = []
        for ref, since in refs_since:
            query = urlencode({"sha": ref, "since": since, "per_page": 100})
            try:
                batch_commits = gh_get(f"repos/{repo}/commits?{query}")
            except GitHubAPIError as err:
                if err.status in (404, 422):
                    print(
                        f"::warning::commits for {ref} unavailable ({err.status}); skipping revert scan",
                        file=sys.stderr,
                    )
                    continue
                raise
            for c in batch_commits:
                if c["sha"] not in seen_commits:
                    seen_commits.add(c["sha"])
                    commits.append(c)

        merge_commits = {p.merge_commit: p.number for p in merged}
        reverts = find_reverts(commits, merge_commits)

    contains: dict[tuple[str, str], bool] = {}

    def is_ancestor(sha: str, head: str) -> bool:
        if not sha or not head:
            return False
        if sha == head:
            return True
        if (sha, head) not in contains:
            try:
                status = gh_get(f"repos/{repo}/compare/{sha}...{head}")["status"]
                contains[(sha, head)] = status in ("ahead", "identical")
            except GitHubAPIError as err:
                if err.status in (404, 422):
                    print(
                        f"::warning::compare {sha[:7]}...{head[:7]} unavailable ({err.status}); treating as non-ancestor",
                        file=sys.stderr,
                    )
                    contains[(sha, head)] = False
                else:
                    raise
        return contains[(sha, head)]

    runs = build_bench_runs(
        workflow_runs,
        pulls,
        reverts,
        jobs_for_run=lambda run_id: gh_get(
            f"repos/{repo}/actions/runs/{run_id}/jobs?per_page=100", key="jobs"
        ),
        is_ancestor=is_ancestor,
        pulls_for_run=lambda run: _commit_pulls(repo, run),
    )
    return runs, reverts


def report(args: argparse.Namespace) -> int:
    """Collect every PR, summarize, and write the reports."""
    raw_pulls = gh_get(f"repos/{args.repo}/pulls?state=all&per_page=100")
    pulls = sorted(
        (collect_pull(args.repo, pr) for pr in raw_pulls),
        key=lambda p: p.number,
    )
    branch_heads: dict[str, list[str]] = {}
    for pr in raw_pulls:
        ref = pr["head"]["ref"]
        sha = pr["head"].get("sha") or ""
        if ref.startswith("batch/") and sha:
            branch_heads.setdefault(ref, []).append(sha)
    split_shared_sessions(pulls)
    raw_runs, reverts = collect_bench(args.repo, pulls, branch_heads=branch_heads)
    runs = attach_bench(pulls, raw_runs, reverts=reverts)
    summary = summarize(pulls) | {"bench": summarize_bench(pulls, runs)}
    if args.json:
        rows = [
            asdict(p)
            | {
                "bench_outcome": p.bench_outcome,
                "rounds_to_pass": p.rounds_to_pass,
                "cost_usd": p.cost_usd,
                "ticket_to_merge_h": p.ticket_to_merge_h,
                "pr_to_merge_h": p.pr_to_merge_h,
            }
            for p in pulls
            if p.rounds
        ]
        with open(args.json, "w") as out:
            json.dump(
                {
                    "repo": args.repo,
                    "summary": summary,
                    "pulls": rows,
                    "bench_runs": [asdict(r) for r in runs],
                },
                out,
                indent=2,
            )
            out.write("\n")
    text = render_markdown(summary, pulls)
    if args.markdown:
        with open(args.markdown, "a") as out:
            out.write(text)
    else:
        sys.stdout.write(text)
    return 0


def check(args: argparse.Namespace) -> int:
    """Fail when a ledger record on the PR is malformed or the latest round blocks."""
    pr = gh_get(f"repos/{args.repo}/pulls/{args.pr}")
    if not pr["base"]["ref"].startswith(args.base_prefix):
        print(f"base {pr['base']['ref']} is outside the review loop; nothing to check")
        return 0
    try:
        pull = collect_pull(args.repo, pr)
    except (ValueError, KeyError, TypeError, json.JSONDecodeError) as err:
        print(f"::error::malformed agent-review record: {err}")
        return 1
    if not pull.rounds or pull.rounds[-1].blocking:
        print(
            f"::error::the latest agent-review round must have no blocking findings "
            f"({len(pull.rounds)} round(s) so far; docs/agents/review-record.md)"
        )
        return 1
    print(f"latest of {len(pull.rounds)} review round(s) has no blocking findings")
    return 0


def main() -> int:
    """Parse the command line and run the subcommand."""
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--repo", default=DEFAULT_REPO)
    sub = parser.add_subparsers(dest="command", required=True)
    rep = sub.add_parser("report", help="metrics over every PR in the repo")
    rep.add_argument("--json", help="write per-PR rows and the summary as JSON")
    rep.add_argument("--markdown", help="append the Markdown report here")
    rep.set_defaults(run=report)
    chk = sub.add_parser("check", help="gate one PR on its ledger")
    chk.add_argument("pr", type=int)
    chk.add_argument(
        "--base-prefix",
        default="",
        help="only gate PRs whose base branch starts with this, e.g. batch/",
    )
    chk.set_defaults(run=check)
    args = parser.parse_args()
    return args.run(args)


if __name__ == "__main__":
    raise SystemExit(main())

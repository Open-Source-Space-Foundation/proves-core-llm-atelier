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
from dataclasses import asdict, dataclass, field
from datetime import datetime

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
REVERTS = re.compile(r"This reverts commit ([0-9a-f]{7,40})")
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
    reverted_by: str = ""  # sha of the commit that reverted the merge
    # Bench run id -> cause, from agent-bench records posted on this PR.
    bench_records: dict[int, str] = field(default_factory=dict)
    bench_passed: list[int] = field(default_factory=list)
    bench_failed: list[int] = field(default_factory=list)

    @property
    def bench_outcome(self) -> str:
        """reverted, bench-caught (a bench failure was its fault), passed, or pending."""
        if self.reverted_by:
            return "reverted"
        if "pr" in self.bench_records.values():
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


def parse_cost(body: str) -> tuple[str, str, float] | None:
    """Return (session, role, usd) from an agent-cost record, or None when there is none."""
    marker = COST_MARKER.search(body or "")
    if not marker:
        return None
    raw = json.loads(marker.group(1))
    if raw.get("role") not in COST_ROLES:
        raise ValueError(f"role must be one of {COST_ROLES}: {raw}")
    if not isinstance(raw.get("usd"), (int, float)):
        raise ValueError(f"usd must be a number: {raw}")
    return str(raw["session"]), raw["role"], float(raw["usd"])


def apply_costs(pull: PullMetrics, records: list[dict]) -> None:
    """Keep the latest cost record of each session on the PR."""
    for record in sorted(records, key=lambda r: r["at"]):
        try:
            cost = parse_cost(record["body"])
        except (ValueError, KeyError, json.JSONDecodeError) as err:
            # Cost is posted after the fact and gates nothing: skip a bad record.
            print(
                f"::warning::PR #{pull.number}: skipped agent-cost record: {err}",
                file=sys.stderr,
            )
            continue
        if cost:
            session, role, usd = cost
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


def parse_bench(body: str) -> tuple[int, str] | None:
    """Return (run id, cause) from an agent-bench record, or None when there is none."""
    marker = BENCH_MARKER.search(body or "")
    if not marker:
        return None
    raw = json.loads(marker.group(1))
    if raw.get("cause") not in BENCH_CAUSES:
        raise ValueError(f"cause must be one of {BENCH_CAUSES}: {raw}")
    return int(raw["run"]), raw["cause"]


def apply_bench_records(pull: PullMetrics, records: list[dict]) -> None:
    """Keep the latest cause per bench run recorded on the PR."""
    for record in sorted(records, key=lambda r: r["at"]):
        try:
            parsed = parse_bench(record["body"])
        except (ValueError, KeyError, json.JSONDecodeError) as err:
            print(
                f"::warning::PR #{pull.number}: skipped agent-bench record: {err}",
                file=sys.stderr,
            )
            continue
        if parsed:
            pull.bench_records[parsed[0]] = parsed[1]


def board_result(jobs: list[dict]) -> bool | None:
    """True if every board job that ran passed, False if one failed, None if none ran.

    A job that was skipped or cancelled never reached a board, and GitHub shows a
    run whose jobs all skipped as green, so it must not count as a pass.
    """
    ran = [
        j["conclusion"]
        for j in jobs
        if j["name"] in BOARD_JOBS and j["conclusion"] in ("success", "failure")
    ]
    return None if not ran else all(c == "success" for c in ran)


def run_kind(run: dict) -> str | None:
    """Classify a bench run by what it tested, or None for a probe on a scratch branch."""
    branch = run["head_branch"] or ""
    if branch.startswith("batch/"):
        return "batch"
    if run["event"] == "push" and branch == "main":
        return "main"
    if run["event"] == "pull_request":
        return "label"
    return None


def find_reverts(commits: list[dict], merge_commits: dict[str, int]) -> dict[int, str]:
    """Map each PR whose merge commit was reverted to the reverting commit's sha."""
    reverted = {}
    for c in commits:
        # git writes the full sha; a hand-edited message may shorten it.
        for short in REVERTS.findall(c["commit"]["message"]):
            for sha, number in merge_commits.items():
                if sha.startswith(short):
                    reverted[number] = c["sha"]
    return reverted


def attach_bench(pulls: list[PullMetrics], runs: list[BenchRun]) -> list[BenchRun]:
    """Give each PR its board runs, and each run the causes recorded for it on any PR."""
    by_number = {p.number: p for p in pulls}
    causes: dict[int, set[str]] = {}
    for p in pulls:
        for run_id, cause in p.bench_records.items():
            causes.setdefault(run_id, set()).add(cause)
    attached = []
    for run in runs:
        for n in run.prs:
            if n in by_number:
                slot = (
                    by_number[n].bench_passed
                    if run.passed
                    else by_number[n].bench_failed
                )
                slot.append(run.id)
        attached.append(
            BenchRun(
                **(asdict(run) | {"causes": tuple(sorted(causes.get(run.id, ())))})
            )
        )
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
        cats = ", ".join(f"{k} {v}" for k, v in sorted(slot["category"].items()))
        outs = ", ".join(f"{k} {v}" for k, v in sorted(slot["outcome"].items()))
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
        causes = ", ".join(
            f"{k} {v}" for k, v in sorted(bench["failed_runs_by_cause"].items())
        )
        outcomes = ", ".join(
            f"{k} {v}"
            for k, v in sorted(bench["merged_reviewed_prs_by_bench_outcome"].items())
        )
        lines += [
            "",
            f"Bench runs that reached a board: {bench['board_runs']} ({kinds or 'none'}).",
            f"Failed runs by cause: {causes or 'none'}.",
            f"Merged PRs by bench outcome: {outcomes or 'none'}.",
        ]
    lines += [
        "",
        "| PR | Ticket | Rounds | First clean round | Ticket to merge (h) | Bench | Cost (USD) |",
        "|---|---|---|---|---|---|---|",
    ]
    for p in pulls:
        if p.rounds:
            ticket = p.ticket or f"(PR open, {p.ticket_source})"
            lines.append(
                f"| #{p.number} | {ticket} | {len(p.rounds)} | {p.rounds_to_pass or '-'} "
                f"| {p.ticket_to_merge_h if p.ticket_to_merge_h is not None else '-'} "
                f"| {p.bench_outcome} "
                f"| {p.cost_usd if p.cost_usd is not None else '-'} |"
            )
    return "\n".join(lines) + "\n"


def _gh_api(path: str) -> list | dict:
    """Run one gh api GET, retrying transient failures."""
    for attempt in range(3):
        try:
            return json.loads(subprocess.check_output(["gh", "api", path]))
        except subprocess.CalledProcessError:
            if attempt == 2:
                raise
            time.sleep(10 * (attempt + 1))
    raise AssertionError("unreachable")


def gh_get(path: str) -> list | dict:
    """GET a REST path with the gh CLI, paging list results by hand."""
    if "per_page" not in path:
        return _gh_api(path)
    items, page = [], 1
    while True:
        batch = _gh_api(f"{path}&page={page}")
        items += batch
        if len(batch) < 100:
            return items
        page += 1


def collect_pull(repo: str, pr: dict) -> PullMetrics:
    """Build one PR's metrics from its REST object, reviews and comments."""
    n = pr["number"]
    reviews = gh_get(f"repos/{repo}/pulls/{n}/reviews?per_page=100")
    comments = gh_get(f"repos/{repo}/issues/{n}/comments?per_page=100")
    records = [
        {"at": r["submitted_at"], "commit": r["commit_id"][:7], "body": r["body"]}
        for r in reviews
        if r.get("submitted_at")
    ] + [{"at": c["created_at"], "commit": "", "body": c["body"]} for c in comments]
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


def collect_bench(repo: str, pulls: list[PullMetrics]) -> list[BenchRun]:
    """Find reverts of fix PRs and the bench runs that put each PR on a board."""
    fixes = [p for p in pulls if p.base.startswith("batch/") and p.merged_at]
    if fixes:
        live = {b["name"] for b in gh_get(f"repos/{repo}/branches?per_page=100")}
        since = min(p.merged_at for p in fixes)
        commits = []
        for branch in sorted(({p.base for p in fixes} | {"main"}) & live):
            commits += gh_get(
                f"repos/{repo}/commits?sha={branch}&since={since}&per_page=100"
            )
        merge_commits = {p.merge_commit: p.number for p in fixes}
        for number, sha in find_reverts(commits, merge_commits).items():
            next(p for p in fixes if p.number == number).reverted_by = sha

    contains: dict[tuple[str, str], bool] = {}

    def is_ancestor(sha: str, head: str) -> bool:
        if (sha, head) not in contains:
            status = gh_get(f"repos/{repo}/compare/{sha}...{head}")["status"]
            contains[(sha, head)] = status in ("ahead", "identical")
        return contains[(sha, head)]

    runs: dict[int, BenchRun] = {}
    page = 1
    while True:
        listing = _gh_api(
            f"repos/{repo}/actions/workflows/{BENCH_WORKFLOW}/runs?per_page=100&page={page}"
        )["workflow_runs"]
        for run in listing:
            kind = run_kind(run)
            # A run that starts while paging shifts the pages, so one can repeat.
            if (
                run["id"] in runs
                or kind is None
                or run["conclusion"] not in ("success", "failure")
            ):
                continue
            jobs = _gh_api(f"repos/{repo}/actions/runs/{run['id']}/jobs?per_page=100")
            passed = board_result(jobs["jobs"])
            if passed is None:
                continue
            head = run["head_sha"]
            if kind == "batch":
                prs = tuple(
                    p.number
                    for p in fixes
                    if p.merged_at < run["created_at"]
                    and is_ancestor(p.merge_commit, head)
                    and not (p.reverted_by and is_ancestor(p.reverted_by, head))
                )
            else:
                prs = tuple(
                    q["number"] for q in gh_get(f"repos/{repo}/commits/{head}/pulls")
                )
            runs[run["id"]] = BenchRun(
                run["id"], run["created_at"], kind, run["head_branch"], passed, prs
            )
        if len(listing) < 100:
            return sorted(runs.values(), key=lambda r: r.at)
        page += 1


def report(args: argparse.Namespace) -> int:
    """Collect every PR, summarize, and write the reports."""
    pulls = sorted(
        (
            collect_pull(args.repo, pr)
            for pr in gh_get(f"repos/{args.repo}/pulls?state=all&per_page=100")
        ),
        key=lambda p: p.number,
    )
    split_shared_sessions(pulls)
    runs = attach_bench(pulls, collect_bench(args.repo, pulls))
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
    except (ValueError, KeyError, json.JSONDecodeError) as err:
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

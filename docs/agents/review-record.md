# Review ledger

Each review round on an agent fix PR leaves one machine-readable record. The
`agent-metrics` workflow reads these records with `tools/agent_metrics.py` to
measure the loop: time from ticket to merge, how many rounds a PR needs, how
many findings of each kind each round finds, what the agents cost, and how the
fixes fared on the bench.

GitHub already records times, commits, CI results and the order of rounds. The
record holds only what GitHub cannot know: what each finding is, and what
happened to the findings of earlier rounds. Whoever reviews, an agent thread or
a CI job, writes the same record.

## Write one record per review round

1. Post the review as a GitHub pull request review (state `COMMENT`), not as
   an issue comment. A review attaches to the head commit, so the `ledger`
   check re-runs on that commit.
2. Write the review for people as usual. End the body with this block:

   ```html
   <!-- agent-review
   {"findings": [
     {"id": "B1", "severity": "blocking", "category": "bug"},
     {"id": "N1", "severity": "non-blocking", "category": "style"}
   ],
    "resolved": {"B0": "fixed"}}
   -->
   ```

3. Do not number the round. The tool numbers rounds by the time of each record.

| Field | Values | Meaning |
| --- | --- | --- |
| `findings[].id` | text, unique in the PR, such as `B1` or `N2` | The name the review text uses for the finding |
| `findings[].severity` | `blocking`, `non-blocking` | A blocking finding stops the merge |
| `findings[].category` | `bug`, `test-gap`, `safety`, `design`, `ci`, `docs`, `style` | The kind of problem |
| `resolved` | map of earlier finding id to `fixed`, `rejected` or `deferred` | What the author did with each finding of the earlier rounds, as this round checked it |

A round that passes has `"findings": []` or only non-blocking findings.

Categories:

- `bug`: wrong behavior in flight or ground code.
- `test-gap`: a test is missing, does not detect the bug it claims to, or is flaky.
- `safety`: could damage hardware, lose the spacecraft, or break a flight rule.
- `design`: wrong structure, layer or interface, though the behavior is correct.
- `ci`: workflow, build or tooling problem.
- `docs`: PR body, docs or comments are wrong or missing.
- `style`: naming, formatting, readability.

## Name the ticket

The tool takes the ticket's start time from, in order:

1. An `agent-ticket` marker in the PR body, for work that has no GitHub issue,
   such as an audit batch:

   ```html
   <!-- agent-ticket {"id": "B05", "opened": "2026-12-24T07:00:00Z"} -->
   ```

   `opened` is when the work was handed to the agent.
2. A closing keyword in the PR body (`Fixes #42`): the issue's creation time.
3. Otherwise the PR's open time. This is a lower bound, and the report says so.

## Record the cost

Whoever runs the loop records each agent session's cost on the PR it worked on,
as a PR comment:

```html
<!-- agent-cost {"session": "session_013c...", "role": "fixer", "usd": 12.16} -->
```

- `session`: the agent session's id.
- `role`: `fixer`, `reviewer` or `other`.
- `usd`: `external_metadata.usage.cost_usd` from `get_session` on that id. It
  is the session's token use at list prices, subagents included. It is an
  estimate: a subscription is not billed per token.

Read it from outside the session, once the session is idle. The field appears
and updates only when a turn ends, so a session that reads its own cost
mid-turn gets nothing or a stale value.

`usd` is the session's running total. A later record from the same session on
the same PR replaces the earlier one. When one session works on several PRs,
post its running total on each PR as that PR finishes, and do not update the
earlier PRs' records: the tool charges each PR the increase since the
session's previous record.

## Record why a bench run failed

The tool reads bench results from GitHub. A bench run counts only when an
`integration-uart` or `integration-radio` job ran to a pass or a fail
(including a timeout); a run whose board jobs were all skipped or cancelled
before finishing tested nothing. Runs on `scratch/*` branches are bisect probes
and do not count. A PR is on the board in a run of its own branch (the
`test-bench` label), or in a batch run whose head holds its merge commit and
not a revert of it.

GitHub cannot say why a run failed. Whoever triages the failure posts one
comment per cause:

```html
<!-- agent-bench {"run": 51554227719, "cause": "unproven"} -->
```

- `run`: the bench workflow run id.
- `cause`: `pr` (the PR's own code or test), `older-bug` (a defect the PR did
  not add), `bench-fault` (the bench, runner or network), or `unproven` (no
  cause shown yet).
- Post a `pr` record on the PR at fault. Post other causes on the PR that ran
  the bench (the batch PR for a batch run). Any concrete cause (`pr`,
  `older-bug`, `bench-fault`) for a run supersedes `unproven` on any PR, so post
  the proven cause once the logs show it (edit the earlier comment to retract a
  mistaken concrete cause).

A failed run with no record counts as `untriaged`. A run with multiple concrete
causes counts once under each, whether posted on different PRs or in the same
or separate comments on one PR. Each merged, reviewed PR gets one bench
outcome:

| Outcome | Meaning |
| --- | --- |
| `reverted` | A commit reverted its merge |
| `bench-caught` | A `pr` record names it: the bench caught its fault |
| `passed` | It was on the board in a passing run |
| `pending` | Not reverted, not blamed (`pr`), and not yet in a passing board run |

## The `ledger` check

On a PR whose base branch starts with `batch/`, the `ledger` job fails until the
latest review round has no blocking findings, and fails when any record does
not parse. It runs when the PR opens, on each push and on each review.

## Read the metrics

Run the `agent-metrics` workflow from the Actions tab, or wait for the Monday
run. The job summary has the tables. The `agent-metrics` artifact has the JSON.
Locally, with `gh` signed in:

```bash
python3 tools/agent_metrics.py report
python3 tools/agent_metrics.py check 42
```

Reviews written before this format, which open with
`VERDICT: ... (N blocking, M non-blocking)`, count as rounds with the category
`unclassified`.

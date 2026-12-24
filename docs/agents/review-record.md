# Review ledger

Each review round on an agent fix PR leaves one machine-readable record. The
`agent-metrics` workflow reads these records with `tools/agent_metrics.py` to
measure the loop: time from ticket to merge, how many rounds a PR needs, how
many findings of each kind each round finds, and what the agents cost.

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

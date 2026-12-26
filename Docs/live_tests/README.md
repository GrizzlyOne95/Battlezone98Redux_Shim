# Live tests

One file per live test or test session, so that log entries from different
branches never touch the same lines. Tests before this folder existed are in
`Docs/LIVE_TEST_LOG.md`; `Docs/LIVE_TEST_BACKLOG.md` lists what still needs a
test.

**After every live test, passed or failed:**

1. Add `YYYY-MM-DD-short-name.md` here, from the template below. Name the
   feature, not just "test": `2026-12-26-intro-cockpit-notice.md`. Runs of the
   same feature in the same PR share a file.
2. Update or delete the row in `Docs/LIVE_TEST_BACKLOG.md`.
3. Correct the status in `Docs/ACTIVE_PATCHES.md`.

There is no index to update: the file names sort by date.

Unless a file says otherwise: GOG 2.2.301, single player, DX11, game window in
the background. Test missions are in `reverse_engineering/test_missions/`.

## Template

```markdown
# Feature that was tested

- **Result:** Pass, Fail or Partial, then what was seen
- **Setup:** what differs from the defaults above, DLL SHA-256 (first 12), number of runs
- **Not covered:** what this test did not show
- **PR, test mission:** #1234, `mission`

## Bugs

- **Open:** what goes wrong and when, #1235
```

Leave out `## Bugs` if the test found none. When a bug is fixed, change its
line to `- **Fixed:** ..., #1236` in the same file. To list the open ones:

```
git grep -n "^- \*\*Open:\*\*" -- "Docs/live_tests/20*.md"
```

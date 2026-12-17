# Read log: <area> / <session id>

Copy this file to `<area>/<session id>.md` in the private companion repo and keep the generated TSV next to it
as `<session id>.tsv`.

## Session

| Field | Value |
|---|---|
| area | <e.g. ax-voice, song-model, it-loader> |
| role | implementer |
| session id | <transcript id> |
| started, ended | <dates> |
| started fresh | yes / no (explain if no) |
| specs read, with version | <spec name> @ <commit or date> |
| BASS spec commit, if read | <commit> |
| libtabby commit at start | <commit> |
| merged in | <libtabby commit that used this work> |

## Not opened

State that none of the forbidden sources in `CONTRIBUTING-CLEANROOM.md` was opened, or list
what was opened by accident and what was done about it.

## Reads that need a word of explanation

Anything outside the specs and this repository: which permissive source or public document was
read, and what was taken from it (behaviour, a field layout, a test value).

| Path or URL | License or kind | What was taken |
|---|---|---|
| | | |

## Generated log (`<session id>.tsv`)

Tab-separated, one line per access, in transcript order. Written by the read-log script, not by
hand.

```
seq	tool	path	sha256	verdict
1	Read	src/version.c	<sha256 of the file as read>	allowed
2	Grep	include/	-	allowed
```

- `tool`: Read, Grep, Glob, or Bash (one line per path a Bash command touched).
- `sha256`: of the file as it was when read; `-` for directories and searches.
- `verdict`: filled in by the allow-list check: `allowed`, `forbidden`, or `review`.

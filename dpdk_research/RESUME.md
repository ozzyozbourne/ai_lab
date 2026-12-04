# Project status: complete

The DPDK 26.11 course is finished. This file used to track a paused run of
the production workflow; that information is now obsolete.

## Status

| Stage | State |
|---|---|
| Research (10 areas) | Done: `research/*.md` |
| Plan + 2 gap-review rounds | Done: `PLAN.md` (30 chapters), machine-readable copy in `_workflow/plan.json` |
| Foundation (shared CSS/JS, template, build scripts) | Done: `assets/`, `_template/`, `common/` |
| Chapters 01 to 30 | Done: page, code, `run.sh`, real `expected_output.txt`, README in each `chapters/NN-*/` |
| Review / verify / fix | Rounds 1 and 2 applied, plus a final fix pass |
| `index.html`, `README.md`, `run_all.sh` | Done |
| Final check | Done: `run_all.sh` passes for all 30 chapters |

## Where to start

- Read `README.md` for the course overview and prerequisites.
- Open `index.html` in a browser (works from `file://`).
- Run `./run_all.sh --env <path>/dpdk-env.sh` to build and run every chapter's
  code; `./run_all.sh --help` lists the options.

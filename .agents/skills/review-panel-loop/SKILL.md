---
name: review-panel-loop
description: >-
  Run an independent multi-model Review Panel Loop (GPT-6.2 Sol High + Claude Opus 5.5 High)
  for deep codebase/product audits, plan critiques, and visual/asset selection juries.
  Orchestrates Round 1 parallel read-only audits, empirical verification spikes for disputed
  platform behavior, an interactive self-contained HTML improvement plan (project reports/ +
  Desktop copy), Round 2 fresh-thread plan critiques, revised execution with real build/test/visual
  verification, and optional 10-variant visual asset juries. Use when asked to "run the review team",
  "review panel loop", "audit with Sol and Opus", "send to the panel", or "panel jury".
---

# Review Panel Loop

A structured, multi-model critique-and-execution loop that uses two independent frontier models (**GPT-6.2 Sol High** and **Claude Opus 5.5 High**) in parallel read-only passes, backed by empirical tests and an interactive HTML plan, so blind spots from one model are caught by the other before code or assets ship.

## Default Panel Roster

Always check `orchestrator_capabilities` once per thread to verify exact model/option IDs on the active machine before spawning reviewers.

| Seat | Provider | Model | Reasoning / Effort | Role |
|---|---|---|---|---|
| **Panelist A** | `codex` | `gpt-6.2-sol` | `reasoningEffort: "high"` | Systems architecture, real-time/concurrency invariants, API/OS edge cases, test rigor |
| **Panelist B** | `claudeAgent` | `claude-opus-5-5` | `effort: "high"` | End-to-end UX clarity, ergonomics, visual hierarchy, accessibility, product-parity gaps |

> Both panelists inspect the **entire** scope independently so their findings overlap and expose disagreements — never silo one strictly to backend and the other strictly to frontend.

## Spawning Discipline (T3 Code)

- Prefer `delegate_task` when available; if `delegate_task` is absent from the active tool list, use `create_threads` with `target` set to each panelist's `providerInstanceId`, `model`, and `options`, then await completion with `t3_thread_wait` and read results via `t3_thread_read`.
- **Fresh thread per round:** Every Round 2 critique or visual jury MUST start a **new** thread/delegate — never reuse Round 1 threads via `t3_thread_send`, so reviewers evaluate the artifact cold without confirmation bias.
- **Strictly read-only reviewers:** Instruct every panelist to make **zero** file edits, **zero** commits, and **zero** external posts (Obsidian/Slack/continuity hooks skipped; return the entire review in-thread to the controller).
- **Verbatim links:** Whenever referencing any panelist thread in reports or user replies, include its exact `link` string verbatim.

---

## Mode 1: Full Product / Engineering Review Loop

Use this loop after an initial working build exists and before declaring a release milestone.

### Phase 1 — Round 1 Independent Audits (Parallel)
Launch **Panelist A** and **Panelist B** simultaneously with an identical context packet:
1. What the product does, how it is built, and the exact workspace path / key files.
2. What existing tools or competitors it aims to replace (parity bar).
3. Evidence artifacts to inspect (live screenshots, test logs, build commands).
4. Audit rubric:
   - **Functionality & Architecture:** correctness, thread/memory safety, OS API failure modes, persistence, security, test gaps.
   - **Ease of Use & Workflow:** first-run clarity, discoverability, recovery from failure/offline states, keyboard & accessibility.
   - **Visual Appeal & Identity:** palette discipline, contrast (WCAG AA), layout density, visual states (active/muted/fault), asset craft.
5. Output contract: ranked `P0 / P1 / P2` findings with exact `file:line` references, concrete failure scenarios, and concise word cap (e.g., `< 25k` words).

### Phase 2 — Synthesis & Empirical Spikes
1. Read both Round 1 reports in full and save copies to the conversation scratch folder for traceability.
2. Group consensus findings vs. single-panelist catches vs. **disagreements / uncertain OS assumptions**.
3. **Run empirical spikes** on any disputed or platform-dependent claim before locking the plan (e.g., measure actual OS API behavior on live hardware instead of guessing from docs).

### Phase 3 — Draft Self-Contained HTML Improvement Plan (v1)
Build a single self-contained HTML plan (follow `html-deliverable-template` if available):
- Save to `<workspace>/reports/<project>-improvement-plan.html` AND mirror to `~/Desktop/<Project>-Improvement-Plan.html`.
- Include: Executive Verdict, Consensus Priority Matrix (`P0 / P1 / P2`), Architecture/UX/Visual workstreams, interactive checklists with 1-line "why" and evidence class (`UNIT`, `LIVE-TEST`, `VISUAL`, `OWNER`), explicit Out-of-Scope/Deferred list, and Verification Gate criteria.
- Sanity-check rendering with `html_preview` (zero console errors).

### Phase 4 — Round 2 Cold Plan Critique (Parallel, Fresh Threads)
Send the v1 HTML plan path + any empirical spike results to **fresh** Panelist A and Panelist B threads. Ask them to attack the plan itself:
- What will still break or regress if executed literally?
- Are any steps over-engineered, mis-ordered, or missing an acceptance test?
- What subtle bugs lurk in the proposed fixes?

### Phase 5 — Revise Plan (v2) & Execute End-to-End
1. Fold Round 2 critiques into the HTML plan (`v2`) and sync the Desktop copy.
2. Implement all `P0` and `P1` workstreams cleanly.
3. Run the full verification matrix:
   - Clean zero-warning builds (frontend + native).
   - Deterministic unit tests (covering every P0/P1 regression).
   - Live functional/hardware verification (e.g., audio DFT isolation + summing, API probes).
   - Live rendered screenshot inspection (never ship UI changes unseen).
4. Update the HTML plan status chip (`v2 — Executed & Verified`), sync Desktop copy, and commit cleanly.

---

## Mode 2: Multi-Variant Visual / Asset Jury

Use when generating logos, icons, hero graphics, or UI artwork (e.g., via Higgsfield CLI).

### Step 1 — Panel Graphic-Slot Consultation (Optional)
If the set of needed graphics is open-ended, share the live UI screenshot, brand palette lock, and credit budget with Panelist A and Panelist B to agree on:
- Exact graphic slots that genuinely improve the interface/presentation (avoiding visual clutter).
- Aspect ratios, format (`vector` SVG vs. raster), and art direction per slot.

### Step 2 — Generate N Candidates Per Slot (Default: 10)
1. Check account balance and per-image cost before batching.
2. Lock the exact brand palette and forbidden treatments across every prompt while varying the **core visual mechanism / composition** across all 10 candidates (never 10 near-identical copies).
3. Download all generated files locally to `<workspace>/reports/assets-jury/<slot>/01..10.*`.
4. Render a clean numbered **contact sheet PNG** (`5×2` grid, large readable labels `01`–`10`) per slot **and** keep full-resolution individual files (plus rendered PNG previews for SVGs so vision models see exact geometry).

### Step 3 — Independent Panel Scoring (Parallel, Fresh Threads)
Send the contact sheet(s) + individual file paths + live UI screenshot + brand constraints to **fresh** Panelist A and Panelist B threads. Require each panelist to:
- Inspect the actual rendered images (not filenames or prompts).
- Score every candidate `01–10` on: **Silhouette / Scalability** (16 px favicon to 512 px hero), **Brand & Palette Fit**, **Craft / Zero Artifacts**, and **UI Harmony**.
- Return their **Top 3 ranked picks** per slot with a decisive `#1` recommendation and brief rationale.

### Step 4 — Consensus Selection & Implementation
1. Combine both panelists' rankings (consensus `#1` wins; on a split, compare both `#1`s against the live UI screenshot and pick the strongest craft + scalability fit, explaining why).
2. Implement each winning asset into the product (e.g., inline/bundled SVG logo, multi-size `.ico`/`.icns` app/tray icon, UI hero/empty-state graphic, README showcase).
3. Rebuild, capture a fresh live screenshot, visually inspect to confirm zero clipping or contrast regression, and commit.

---

## Cross-Machine Handoff Pattern (e.g., Windows ↔ macOS)

When continuing a project onto a second linked machine (such as a Mac mini via T3 Code):
1. Push the verified baseline + `.agents/skills/review-panel-loop/SKILL.md` to GitHub first.
2. Send a concise handoff message via `t3_thread_send` to the target machine's thread containing:
   - GitHub repo URL & branch/commit SHA.
   - Shared assets/UI/protocol contract to reuse vs. platform-native layer to build.
   - Exact controller coordinates (`environmentId` + `threadId`) so the remote agent can ask questions mid-build.
   - Explicit instruction to run **Review Panel Loop (Mode 1)** on that machine once the native build passes smoke/functional tests, apply revisions, re-verify, and push alongside the first platform on GitHub.

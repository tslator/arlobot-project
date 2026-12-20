# Architecture Index — Template

Template for the **index document** of an architecture document set, codifying the
format used by the legacy architecture docs
([`lgmc-index.md`](../architecture/legacy/main-control/lgmc-index.md),
[`lgsc-index.md`](../architecture/legacy/system-control/lgsc-index.md)) and the
current-state sets rendered with PlantUML
([`mc-index.md`](../../main-control-project/docs/architecture/mc-index.md),
[`scb-index.md`](../../system-control-project/docs/architecture/scb-index.md)).

Every architecture document set (a group of viewpoint documents plus diagrams for one
system) starts with one index document named `<prefix>-index.md`, where `<prefix>` is
the set's short slug (e.g. `lgmc`, `lgsc`, `mc`, `scb`). All documents, diagrams, and
links in the set reuse that prefix.

Diagram sources may be **Mermaid** (`.mmd`) or **PlantUML** (`.puml`) — the format is
renderer-neutral; the index must state which tool and pinned version the set uses
(see [Diagram conventions](#diagram-conventions) and `arch-tooling-selection`).

## Governing architecture skills

Each part of the set is owned by a library skill; cite the skill in the document when
a convention below is applied or deviated from.

| Set part | Skill that governs it |
|---|---|
| Purpose brief (who reads it, what decision it supports) | `arch-diagram-purpose` |
| Which viewpoints the set covers; one abstraction level per diagram | `arch-viewpoints` |
| Extracting elements/relationships from code, config, docs | `arch-evidence-model` |
| Notation + tool choice, free/open-source filter, pinned versions | `arch-tooling-selection` |
| PlantUML authoring/rendering (primary for UML-family views) | `arch-plantuml` |
| Mermaid authoring (flowcharts / architecture / design diagrams) | `arch-mermaid-flowcharts`, `arch-mermaid-architecture`, `arch-mermaid-design-diagrams` |
| Sequence / state / deployment view semantics | `arch-sequence-diagrams`, `arch-state-machine-diagrams`, `arch-uml-deployment-views` |
| Evidence ledger grading and citation | `arch-evidence-model`, `arch-review-assumptions` |
| Cross-view name reconciliation | `arch-validate-cross-view` |
| Parse/render validation | `arch-validate-syntax-rendering` |
| Embedding diagrams in Markdown (alt text, source links) | `arch-diagram-docs-integration` |
| Source vs. rendered artifacts in version control | `arch-diagram-source-control` |
| Done-criteria for the set | `arch-acceptance-criteria` |

## Format rules

1. **Title** — `# <System name> Architecture — Index`.
2. **Intro paragraph** — one sentence: "Architecture documentation for the **<system
   description>** in [`<source path>`](<link>) (<product / hardware context>)."
3. **Preamble bullets** — exactly these four bolded bullets, in this order:
   - **Purpose** — who reads these documents and what they need to be able to do.
   - **Scope** — what is covered and what is explicitly out of scope (e.g. current
     state only, no proposed designs; sibling or rewrite codebases named).
   - **Evidence** — the citation rule (every factual claim cites `file:line` under the
     source tree) and where uncitable claims are recorded (the evidence ledger
     document, with **assumption** / **unknown** labels).
   - **Diagrams** — where diagram sources live, their file-name pattern and
     extension, the rendering tool with its **pinned version**, where rendered
     artifacts are stored, and how the host (GitHub/VS Code) previews the sources.
4. **`## Document set` table** — one row per document in the set, columns:
   - **Document** — relative Markdown link to the file.
   - **Viewpoint** — the architecture viewpoint the document covers (e.g.
     Context (C4 L1), Logical / container, Runtime, Data / protocol, Deployment,
     Development); use `—` for non-viewpoint documents.
   - **Answers** — the question the document answers, phrased plainly.
   List the evidence ledger last; a maintenance-notes document goes just before it.
5. **`## Shared glossary`** — heading reads
   `## Shared glossary (names used identically across all views)`. One bullet per
   term: `**<term>** — definition`. Terms are the names every view must spell and mean
   identically: subsystems, sibling systems, processes/daemons, hardware boards and
   links (with concrete parameters such as device files, baud rates, protocols),
   key directories, users, and naming conventions. Inline `file:line` citations and
   **assumption** labels are allowed inside glossary entries.
6. **Links** — all cross-references are relative Markdown links; sibling documents in
   the same set are linked as `<prefix>-<name>.md` without directories.

## Diagram conventions

One diagram per source file; filename = diagram name = `<prefix>-<name>` plus the
tool's extension. Rendered artifacts (SVG, and PNG where the host benefits) are
co-located with the documents or in a `diagrams/` directory beside them, and are
treated as build products, never hand-edited (`arch-diagram-source-control`).

Conventions shared by every diagram in the set, stated in each diagram's legend
(`arch-acceptance-criteria`):

- **solid border** = current state · **dashed border** = proposed / target phase /
  wiring pending. Nothing speculative is drawn solid.
- Color is always paired with shape or stereotype, never color-only.
- One abstraction level per diagram; the level is stated in the diagram title
  (`arch-viewpoints`).
- Every element traces to a row in the evidence ledger.

### Mermaid variant

- Sources: `<prefix>-*.mmd` in [`diagrams/`](diagrams); rendered SVGs alongside.
- Record the Mermaid version the set requires (e.g. "Mermaid ≥ 10") and the
  renderer used (Kroki, CLI, or host preview) — `arch-mermaid-rendering`,
  `arch-mermaid-host-compatibility`.
- Check version support and stability of the diagram kind first; fall back to
  clearly labeled flowchart-based views when a richer kind is unstable on the host
  (`arch-mermaid-architecture`, `arch-mermaid-design-diagrams`).
- GitHub/VS Code preview `.mmd` sources directly, so sources double as reviewable
  text.

### PlantUML variant

- Sources: `<prefix>-*.puml` in a source directory (e.g. `src/` beside the
  documents); render with `-tsvg` and `-tpng` co-located.
- PlantUML is the **primary** tool for UML-family views (sequence, state, component,
  deployment, use case); Mermaid covers only a subset and is a fallback only when
  PlantUML is unavailable, with lost kinds recorded as gaps
  (`arch-tooling-selection`, `arch-plantuml`).
- Pin the PlantUML (and JRE / Graphviz, or note `!pragma layout smetana` when
  Graphviz is absent) versions in the tooling record; never leave versions
  unpinned.
- Vendor shared style includes locally and reference them by relative path
  (e.g. `src/style.puml`); **never** use remote `!include` URLs in committed
  source (`arch-plantuml`). If the C4-PlantUML macro library is not vendored,
  say so and declare the plain-rectangle shape/color conventions in each legend
  (`arch-c4-plantuml` deviation).
- Parse gate before commit: `plantuml -checkonly <prefix>-*.puml`; verify every
  render exists and is nonempty (`arch-validate-syntax-rendering`).

## Evidence ledger document

`<prefix>-evidence.md` is mandatory and always graded (`arch-evidence-model`):

- **F** (fact — confirmed in supplied sources) / **A** (assumption) /
  **U** (unknown).
- One table row per claim: `| # | Grade | Claim | Evidence |`, with evidence as
  `file:line` citations relative to the source tree (plus brief/requirement IDs
  where applicable).
- Assumptions and unknowns must appear **dashed** in the diagrams; the ledger and
  the diagrams must agree (`arch-review-assumptions`, `arch-validate-cross-view`).

## Optional validation sections

Sets that must prove internal consistency (multi-diagram sets, cross-team
contracts) may add, in the index or a dedicated document:

- **Cross-view identity table** — shared names reconciled across all views, one
  row per element with a decision per divergence (`arch-validate-cross-view`).
- **Acceptance checklist** — done-criteria checked off: one level per diagram,
  legend completeness, parse gate and nonempty renders, alt text + source link
  per embed (`arch-acceptance-criteria`, `arch-diagram-docs-integration`).
- **Tooling record** — renderer + pinned versions, layout engine, vendored
  includes, deviations, and the exact reproduce commands
  (`arch-tooling-selection`, `arch-plantuml` / `arch-mermaid-rendering`).

## Skeleton

```markdown
# <System Name> Architecture — Index

Architecture documentation for the **<system description>** in
[`<source-dir>/`](<relative path>) (<product / hardware context>).

- **Purpose:** support engineers *<what readers must be able to do>* —
  <why understanding X, Y, Z is required>.
- **Scope:** <what is covered>. <explicit exclusions, with links to where they
  are documented, if anywhere>.
- **Evidence:** every factual claim cites `file:line` under `<source-dir>/`.
  Claims that could not be cited are labeled **assumption** or **unknown** in
  [<prefix>-evidence.md](<prefix>-evidence.md).
- **Diagrams:** <Mermaid|PlantUML> sources in [`<dir>/`](<dir>)
  (`<prefix>-*.mmd|puml`), rendered SVGs alongside (rendered via <renderer>,
  <tool> ≥ / = <pinned version>). <host preview note: GitHub/VS Code preview
  the sources directly | renders are embedded with source links>.

## Document set

| Document | Viewpoint | Answers |
|---|---|---|
| [<prefix>-overview.md](<prefix>-overview.md) | Context (C4 L1) | What the system is, what it talks to, over what links |
| [<prefix>-modules.md](<prefix>-modules.md) | Logical / container | How the system decomposes and where logic lives |
| [<prefix>-runtime.md](<prefix>-runtime.md) | Runtime | Startup sequence, scheduling, concurrency, IPC |
| [<prefix>-protocols.md](<prefix>-protocols.md) | Data / protocol | Framing and message flow on each external link |
| [<prefix>-deployment.md](<prefix>-deployment.md) | Deployment | OS bring-up, install, field updates |
| [<prefix>-development.md](<prefix>-development.md) | Development | Build system, tests, dependencies, versioning |
| [<prefix>-maintenance-notes.md](<prefix>-maintenance-notes.md) | — | Maintenance-critical findings and hazards |
| [<prefix>-evidence.md](<prefix>-evidence.md) | — | Evidence ledger: facts, assumptions, unknowns |

## Shared glossary (names used identically across all views)

- **<Term (abbreviation)>** — <definition; include concrete identifiers such as
  device files, baud rates, protocols, paths, versions>.
- **<Term>** — <definition> (**assumption**: <reason it could not be cited>).
```

## Notes from the legacy sets

- The document set is tailored per system: the main-control set adds
  `lgmc-hardware.md` and `lgmc-state-machine.md`; the system-control set adds
  `lgsc-alignment.md`. Keep the stable core (overview, modules, runtime, protocols,
  development, maintenance-notes, evidence) and add viewpoint documents only where
  the system warrants them.
- Viewpoint names follow a small shared vocabulary: Context (C4 L1), Logical /
  container, Runtime, Runtime / behavioral, Data / protocol, Deployment,
  Development.
- The evidence ledger document is mandatory; the index's **Evidence** bullet always
  points to it.
- The legacy sets rendered Mermaid via Kroki; the current-state sets
  (`mc`, `scb`) render PlantUML locally with a vendored shared style. Both comply —
  record the tool and pinned version in the **Diagrams** bullet and the tooling
  record, and keep one tool per set (`arch-tooling-selection`).

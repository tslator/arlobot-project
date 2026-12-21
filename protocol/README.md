# protocol/ — spec and codegen

`spec.yaml` is the machine-readable source of truth for the ArloBot Core
link protocol: messages, enums, STATUS flags, the 19 config keys with
defaults and ROM bounds, and timing constants. It is a re-expression of
the frozen authority
[`docs/specs/arlobot-protocol-v0.md`](../docs/specs/arlobot-protocol-v0.md)
(and the bounds in `docs/specs/safety-v0.md`) — never invent values here
that the frozen docs do not ground.

## Editing the spec and regenerating

1. Edit `protocol/spec.yaml`.
2. Regenerate all committed outputs from the repo root:

   ```sh
   .venv/bin/python -m arlobot_codegen
   ```

   Outputs: `protocol/DESIGN.md`, `firmware/gen/arlobot_codec.{h,c}`,
   `host/src/arlobot/gen/codec.py`, and `protocol/vectors/*.json` (golden
   conformance vectors: one file per message, `envelope_edge.json` for the
   seq-wrap and CRC-placement pairs, `negatives.json` for the negative
   cases — bad CRC, truncated frame, unknown message ID, oversized payload
   — each carrying its expected codec error and NACK code, `index.json` as
   manifest). All are committed (repo-plan-v0 D10); never hand-edit them.

## The regen-diff gate

`tools/check_codegen.py` (CI step 1, with `protocol/codegen/audit_spec.py`)
regenerates every output into a temp dir, asserts a double run is
byte-identical, and fails if any committed file is missing, stale, or
hand-edited. If it fails, run the regenerate command above and commit the
result.

## Reference

- Frozen protocol spec: [`docs/specs/arlobot-protocol-v0.md`](../docs/specs/arlobot-protocol-v0.md)
- Generated human-readable reference: [`DESIGN.md`](DESIGN.md)
- Generated golden vectors: [`vectors/`](vectors/) (replayed by the P3b
  parity tests in `firmware/test/` and `host/tests/`)
- Generator source: [`codegen/src/arlobot_codegen/`](codegen/src/arlobot_codegen/)

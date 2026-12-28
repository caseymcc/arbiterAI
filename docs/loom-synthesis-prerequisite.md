# Step 10: historical Pocket TTS setup access prerequisite

**Resolved locally on 2026-12-28:** the prepared three-voice installation now
exists and all selected assets match the pinned lock. Inference needs no
publisher credentials. The online planner still reports a gate; no new terms
were accepted or access controls bypassed. See
[the native synthesis evidence](loom-synthesis-evidence.md) for implementation
and measured results. The diagnostic below records the earlier blocked run.

On 2026-12-23, step 10's setup prerequisite was rechecked before adding
synthesis mappings. The pinned acquisition planner still exits **1**:

```json
{
  "kind": "action_required",
  "provider": "hf",
  "repository": "kyutai/pocket-tts",
  "reason": "gate",
  "account": null,
  "credential_source": "hf auth login",
  "retry_after": 0
}
```

The diagnostic is `kyutai/pocket-tts: access approval is required at
https://huggingface.co/kyutai/pocket-tts`. This is a setup access limitation,
not evidence of a native runtime or GPU failure. No prepared Pocket TTS
installation exists in this task's package directory.

The exact command in the supplied project container was:

```sh
PYTHONPATH=/mm/task/feasibility/wheel \
  /mm/task/feasibility/fetch-venv/bin/python -m loom.model.fetch_main \
  /mm/task/feasibility/library/model/kyutai/pocket-tts/model.json \
  --preset=streaming \
  --output=/mm/task/feasibility/packages/pocket-tts \
  --dry-run --json --no-input
```

The setup-only Python fetcher is `hrx-loom` 0.3.0. The library remains pinned to
`8966651c36f2895cd53ac904e32954f9213a4c55`, and the native system to
`0c6717c6e97a6c8a319599f48f15f7f888c1558f`. The inspected card SHA256 is
`550f4d79f53587b97c1931f29f5762a25071107099172473aaef7a16c477b5b3`;
its `model.json.lock` SHA256 is
`e436975f2c28acc1f23a6a50526ddb93ea16d25d7832b9a60b3b3534e7fa262b`.

To resume, provision publisher-approved setup access through the worker's
credential mechanism, or supply a prepared installation matching that card
and lock. Do not put credentials in comments or the repository. The required
selection remains `streaming` / `speech` / `english-three-voices` / `source`.
The checkpoint revision is `7f364c05d1be3faf2b234cdbe4cbb68a026d4218`,
the tokenizer revision is `00eac05ed3d16bdc3f6b5d598874019c34a89214`,
and the voice-reference revision is
`323332d33f997de8394f24a193e1a76df720e01a`. Only Alba, Marius and Anna
belong to this selection; Jean is excluded.

Source inspection confirms a native service entry point,
`loom_serve_speech_service_try_open`, with independently owned F32 waveform
blocks and explicit consumption/retirement. The publisher card declares
mono 24 kHz output in 1,920-sample blocks, PCM16LE encoding and speed 1.
These are upstream contracts, **not newly verified ArbiterAI capabilities**.
The facade defaults to `voice="alloy"`; step 10 must reject that unsupported
voice explicitly rather than silently substitute a stock voice.

After access is available, implement and falsify the bounded facade/native
translation, then qualify a stock voice through network-isolated native
execution and an installed C++17 consumer. Reuse the existing owner/gate/drain
path. The publisher's `test/speech_check.py` supplies replay, chunking,
voice and invalid-control invariants, but uses an HTTP server and does not
provide independent perceptual quality references; it cannot itself satisfy
this task's in-process qualification. Define and measure the required
package-specific audio quality/reference tolerances as part of that work.

No runtime code, tests, dependency pins or provider claims changed in this
prerequisite check. The existing Loom-disabled `Loom*` tests passed **5/5**
using `./build/linux_x64_debug/arbiterai_tests --gtest_filter='Loom*'`.
No tests were added or changed, so there are no new falsification records.
No build or inference ran, no deployment was stopped and no weights or voice
recordings were acquired. Step 10 remains open, as do steps 11–15.

The planner JSON and unchanged-test log are retained under
`$MM_TASK_DIR/step10-evidence`; the task attachment carries the same diagnostics.

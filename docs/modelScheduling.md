# Local execution-start estimator implementation

The library's `SchedulingSnapshot` is a value observation for one live
`SlotEngine` generation. It contains capacity, occupied slots, accepted waiting
demand and an optional advisory number of milliseconds until a hypothetical
request joining the **back of the current execution queue** acquires a slot.
The hypothetical request's own tokenization, loading, prefill and generation
are excluded. This is neither first-token nor completion latency.

Waiting demand also includes scheduler Queued, Tokenizing and
WaitingAccelerator stages. Those stages have no known future engine arrival
order: their tokenization time and future arrival are deliberately excluded
from the execution-queue simulation. Direct library work is observable only
after `SlotEngine::submit` (including submission by `run`).

## Formula and bounds

Each successful request supplies its wall-clock slot acquisition-to-release
duration, including preparation, prefill and generation. Queue-to-slot
latency is never a service sample. Failed, cancelled, rejected and withdrawn
requests supply no normal service samples. Timing covers scheduler and
library entries, independently of `jobId`.

History retains at most **32** successful durations for the current comparable
request profile. A prediction needs at least **3** matching samples completed
within **60 seconds**, measured with a monotonic clock. Their arithmetic mean
is `S` milliseconds. Each sample also records the peak occupied slot count
during its service. Only samples with peak occupancy equal to
`min(capacity, busy + execution_waiting + 1)` are used. In particular, solo
measurements do not predict saturated continuous batching. Peak occupancy is
a coarse batching comparison, not a model of individual decode steps.

Initialize a minimum heap with one availability time per slot: zero for each
free slot and `max(1 ms, S / 4, S - active_age)` for each occupied slot. Visit
the current execution queue in admission order, replacing its earliest
availability `t` with `t + S` for each queued request. The hypothetical
request's estimate is the earliest remaining availability, rounded **up**
to an integer millisecond. The residual floor keeps overdue occupied slots
from implying certain immediate admission. The simulation includes jobs
selected from the engine deque but not yet assigned a slot.

When simulation is needed, polling simulates at most **256** execution-waiting
requests; longer queues return unknown. Nonfinite or out-of-range results also return unknown.
Counters remain authoritative regardless of estimator eligibility or bounds.

## Comparability and invalidation

A profile requires identical effective request priority, prompt token count, output-token ceiling and
resolved sampling settings (excluding random seed). Prompt content and actual
output length remain variable; this is a recent mean for a cost class, not
a token-level prediction. An incompatible profile clears history and
invalidates in-flight samples. Work starting alongside a different or already
invalidated profile cannot supply a normal service sample even if that other
work finishes first. Equal-priority execution requests retain FIFO admission;
mixed priorities invalidate history because their priority/fairness batching
costs are not modelled. An enabled shared host session cache is unsupported even
with `cache_prompt: false`: exporting a displaced record adds variable preparation
work. Changing its RAM cap invalidates history and in-flight samples, including
an enable/disable cycle between observations; setting the same cap preserves them.
Cache-prompt requests, LoRA, multimodal input,
speculative decoding, prefill yielding, grammars and reasoning-budget sampling
currently have no supported delayed-start cost profile. Oversized sampling
profiles (over 8192 bytes) are unsupported.

Engine-local model, variant, context, backend, slot count, checkpoint settings and
other execution settings are immutable for its lifetime; the shared host-cache cap
is handled separately above. Reload/replacement
creates cold history owned by the replacement generation. Earlier accepted
scheduler stages remain model-owned; old engine waiting/active work and
history do not attach to the replacement.

Every ComputeGate open-to-closed transition changes a pause epoch. A currently
closed gate overrides every estimate, including idle zero. Samples predating
that epoch or interrupted by it are ineligible, even when the complete pause
happens between engine steps or telemetry polls. Acquisition racing with an
already closed gate also makes that service ineligible.

Queued and in-flight exclusive engine tasks block estimates and invalidate
history, including after the exclusive task leaves the deque. An observed
compute-lock wait invalidates that engine's history and active samples.
Concurrent active engines are conservatively treated as sharing compute,
even on different devices or CPU backends: estimates are unknown while
another engine is active. Overlap changes a process-wide epoch so old or
overlapped samples cannot silently become eligible after contention ends.
Exclusive work likewise changes that epoch and blocks other engines.
Work that acquires a slot while another engine or exclusive task is active is
ineligible even if the other work finishes first.
Unobserved external device users can still change performance.

An unblocked engine with enough immediately usable free slots to admit all
execution-waiting work and the hypothetical request returns **zero**, without
requiring history. Otherwise insufficient, stale, incompatible or invalidated
history returns **unknown**, never zero. A stopped engine returns unknown.

## Lifecycle and locking

The per-model accounting mutex protects early demand, generation-owned
execution/active lists, counters, request ownership and history together.
Execution entries move to the active list atomically with waiting-to-busy
counters. List insertion/removal is constant time; acquisition also updates
peak occupancy of the bounded set of actual engine slots.

Lock order is existing runtime/scheduler/engine-queue locks, then model
accounting, then shared-execution observation, then ComputeGate observation.
Gate wait callbacks execute with its mutex released. Accounting never takes
earlier locks, calls client code, decodes, tokenizes or serializes JSON.
Returned snapshots retain no engine handle.

Polling reserves no capacity and makes no latency promise. Capacity is the
actual number of execution slots, not a recommended client concurrency or
throughput guarantee. Models sharing a GPU do not have independent throughput
capacities.

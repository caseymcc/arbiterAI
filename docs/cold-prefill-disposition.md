# Cold prefill acceptance disposition — task #1110, step 6

On 2026-12-20, after the missing quiet control was reported, the user answered:

> continue without quiet, this host is performning other work all the time so performance test will not be do-able as this is the only host. Don't require performance test for acceptance here.

This instruction removes controlled performance testing as an acceptance
requirement on this host. Step 6 is resolved by that explicit disposition,
not by a successful performance replay. No further long-context performance
collection is needed for delivery. GPU locks still apply to functional
model-backed verification; the host's lack of quiet enforcement must remain
visible in any future measurement report.

## What the evidence supports

All 27 prior performance jobs requested quiet, but the host ignored it.
The raw logs and timestamps remain in task attachments **4251**, **4264**
and **4269**; the control audit and reduced functional timing checks are in
**4278**, with report **4279**. No observation is removed or reclassified as
a controlled measurement.

- The original fixed-50 comparisons were 1.892–1.955x baseline for every
  generator; fixed 25 was 3.918–3.971x.
- Later fixed-50 comparisons include misses at 2.218–2.219x, 2.004x and
  5.804x. The [diagnostic](cold-prefill-diagnostics-results.md) and
  [replication](cold-prefill-replication-results.md) reports retain all trials.
- The original sustained observations show the cost of fixed 50 versus
  fixed 25: mean cold TTFT +53.4%, completion +53.0%, and uncached
  wall-prefill throughput -34.8%. These are shared-host observations,
  not a controlled prediction for another run.

The <=2x per-generator reference target is **unproven**, with retained
numeric misses. Waiving performance acceptance does not change that threshold
or turn those misses into passes. Missing quiet does not establish the cause
of the variability. Functional harness success establishes overlap, progress
and lifecycle behavior, not the numeric performance target.

## Delivery scope

Deliver the existing fixed `prefill_yield=50` setting as a documented choice
for giving ongoing generators a larger collective accounted share than 25,
with a longer cold start as the accepted trade-off. Do not describe it as a
verified <=2x latency guarantee. Keep the reusable opt-in benchmark,
timestamp analysis and multi-generator lifecycle coverage.

No adaptive policy or new runtime option is added. At configured shares
<=50, the proposed boost and fixed 50 intentionally use the same percentage
during the full-contention trigger. Adaptation would restore the lower
configured share outside that trigger; the retained evidence does not
justify implementing it, and it cannot be assumed to fix the observed
full-contention misses. Conditional implementation steps 2 and 3 remain
unnecessary under this disposition. No scheduler, threshold, prefill piece
budget or production option changes are needed by this step.

The planned nine-job traced reference replay was never started and is no
longer required for acceptance. Its paired timing analysis has syntax/CLI
checks and reduced functional observer verification, but no fresh traced
reference dataset; do not claim otherwise.

Step 7 remains required: update server guidance with these limits, run the
repository build and full test binary, exercise available model-backed
paths and catalog/schema coverage, and report named skips and limitations.
This documentation-only disposition adds or changes no tests; there is no
new behavior assertion to falsify and no build change.

The [step 7 verification record](cold-prefill-final-verification.md) tracks
the server guidance, completed checks and outstanding final gates.

"""Source gates for F-APPLY-CEILING -- the transition clock ceiling.

Split out of build.py so the build script stays under its size ratchet; build.py
owns the CLI and passes its paths and check helpers in through `ctx`. Nothing
here imports build.py, so the dependency runs one way only.

Every rule here guards an ORDERING, which is the worst kind of property to lose
silently: the apply still succeeds, the clocks still end up where the profile
asked, the log still says "severity=success", and the only symptom is a driver
that falls over during a profile switch on a machine under load.

The measured incident (2026-09-13 13:43, greencurve_debug.txt + nvlddmkm event
153): profile 3 held its 2957 MHz ceiling with a FLATTEN tail, so no NVML pin
was armed. Switching to profile 4 (HARD pin, same 2957 MHz) reset the curve to
stock, then wrote the new curve with a +475 MHz selective offset all the way to
point 126 -- tail readback 2947..3637 MHz -- and pinned the clock 1.21 s later.
The control case is in the same log: the HARD -> HARD switch a minute earlier
kept the previous pin armed across the identical curve batch and survived.

`ctx` is any object exposing SOURCE_DIR.
"""
import os
import re
import sys


def _p(ctx, name):
    return os.path.join(ctx.SOURCE_DIR, name)


# Every Linux shard that reads or writes F-APPLY-CEILING transaction state.
_LINUX_CEILING_TRANSACTION_SHARDS = (
    "linux_apply_ceiling.h", "linux_apply_ceiling_transaction.h",
    "linux_backend_rollback.h", "linux_backend_reset.h",
    "linux_backend_apply_context.h", "linux_backend_preflight.h",
    "linux_apply_baseline.h", "linux_apply_graphics_submission.h",
    "linux_apply_modeled_review.h", "linux_backend_mutation.cpp",
)
# A function-local `static` variable is the same ambient state as a file-scope one.
_ANY_MUTABLE_STATIC = re.compile(
    r"^[ \t]+static\s+(?!inline\b|constexpr\b|const\b)[^(;]*[;=]", re.M)
# A namespace-scope transaction (static or not, value or pointer) is shared
# ambient state too; transactions are only locals and parameters.
_FILE_SCOPE_TRANSACTION = re.compile(
    r"^(?:static\s+)?(?:const\s+)?LinuxApplyCeilingTransaction\b[\s*&]*[A-Za-z_]\w*\s*[=;{\[]", re.M)
_RETIRED_CEILING_STATICS = re.compile(
    r"\bg_linux(?:ScopedCurveCeilingTransition|CeilingArmResult|CeilingArmed|"
    r"CeilingWriteAttempted|CeilingPlan|OutgoingHadHardPin|OutgoingCeilingMHz)\b")
# A file-scope `static T name ...;` (not a function, inline helper or constant).
_FILE_SCOPE_MUTABLE_STATIC = re.compile(
    r"^static\s+(?!inline\b|constexpr\b|const\b)[^(;]*;", re.M)
# Daemon callers that own a local LinuxApplyCeilingTransaction must never store
# it in static, file-scope, or thread_local storage either.
_LINUX_CEILING_OWNER_FILES = (
    "linux_daemon.cpp", "linux_auto_restore_runtime.h",
)
_STATIC_TRANSACTION = re.compile(
    r"\bstatic\s+(?:volatile\s+)?(?:const\s+)?LinuxApplyCeilingTransaction\b")
_LOCAL_CEILING_DECLARATION = re.compile(
    r"^[ \t]+LinuxApplyCeilingTransaction\s+ceiling\s*=\s*\{\s*\}\s*;", re.M)
_CPP_COMMENT_OR_STRING = re.compile(
    r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*', re.S)


def _strip_cpp_comments(text):
    """Strip C/C++ comments while preserving string/char literals and newlines."""
    return _CPP_COMMENT_OR_STRING.sub(
        lambda m: m.group(0) if m.group(0)[0] in ('"', "'")
        else ("\n" * m.group(0).count("\n") or " "),
        text)


def _forbid_linux_ceiling_ambient_state(ctx):
    """Transaction state lives only in the caller-owned value.

    A file-scope or thread_local copy compiles and silently leaks one
    transaction's clamp into the next -- and, with several GPUs, into another
    card's apply. Each reader is handed its LinuxApplyCeilingTransaction.
    """
    for name in _LINUX_CEILING_TRANSACTION_SHARDS:
        with open(_p(ctx, name), "r", encoding="utf-8", errors="replace") as handle:
            text = handle.read()
        code = _strip_cpp_comments(text)
        match = _FILE_SCOPE_MUTABLE_STATIC.search(code) or _ANY_MUTABLE_STATIC.search(code) \
            or _RETIRED_CEILING_STATICS.search(code) or _FILE_SCOPE_TRANSACTION.search(code) \
            or re.search(r"\bnamespace\b", code) or re.search(r"\bthread_local\b", code)
        if match:
            found = match.group(0).splitlines()[0]
            print("Regression source check FAILED (must be absent): "
                  f"{name} keeps apply-ceiling state outside the explicit "
                  f"LinuxApplyCeilingTransaction ({found})")
            sys.exit(1)
    for name in _LINUX_CEILING_OWNER_FILES:
        with open(_p(ctx, name), "r", encoding="utf-8", errors="replace") as handle:
            text = handle.read()
        code = _strip_cpp_comments(text)
        match = _STATIC_TRANSACTION.search(code) or _FILE_SCOPE_TRANSACTION.search(code) \
            or _RETIRED_CEILING_STATICS.search(code) or re.search(r"\bthread_local\b", code)
        if match:
            found = match.group(0).splitlines()[0]
            print("Regression source check FAILED (must be absent): "
                  f"{name} keeps LinuxApplyCeilingTransaction in ambient storage ({found})")
            sys.exit(1)


def _require_transaction_spans_rollback(ctx, name, start, end, operation, rollback, label):
    """In one code path, the transaction the operation ran with is the one its
    post-commit rollback reads: exactly one declaration, the operation and the
    rollback both after it, and no second transaction in between."""
    with open(_p(ctx, name), "r", encoding="utf-8", errors="replace") as handle:
        text = handle.read()
    begin = text.find(start)
    finish = text.find(end, begin + len(start)) if begin >= 0 else -1
    block = text[begin:finish] if begin >= 0 and finish > begin else ""
    decl_match = _LOCAL_CEILING_DECLARATION.search(block)
    at_declaration = decl_match.start() if decl_match else -1
    at_operation = block.find(operation, at_declaration + 1) if at_declaration >= 0 else -1
    at_rollback = block.find(rollback, at_operation + 1) if at_operation >= 0 else -1
    # Between the operation and its rollback the transaction must not be reset
    # or replaced: the rollback reads the clamp the operation recorded.
    between = block[at_operation:at_rollback] if 0 <= at_operation < at_rollback else ""
    reset = re.search(r"\bceiling\s*=(?!=)|\bceiling\s*\{|linux_apply_ceiling_begin\(\s*ceiling", between)
    if (block.count("LinuxApplyCeilingTransaction") != 1 or at_declaration < 0 or
            at_operation < 0 or at_rollback < 0 or reset):
        print(f"Regression source check FAILED: {label} ({name})")
        sys.exit(1)


def check_all(ctx, require_text, forbid_text, require_order_in_operation):
    policy_h = _p(ctx, "apply_clock_ceiling_policy.h")
    # Bound once under a name the later `policy_h` rebinding cannot shadow: the
    # clock-ceiling rules are checked again after this function switches
    # `policy_h` to curve_point_offset_policy.h.
    ceiling_policy_h = policy_h
    apply_cpp = _p(ctx, "gpu_backend_apply.cpp")
    guard_h = _p(ctx, "gpu_backend_apply_ceiling.h")
    reset_cpp = _p(ctx, "gpu_backend_reset_baseline.cpp")
    transaction_h = _p(ctx, "linux_transaction.h")
    linux_mutation_cpp = _p(ctx, "linux_backend_mutation.cpp")
    linux_ceiling_h = _p(ctx, "linux_apply_ceiling.h")
    require_text(apply_cpp, "scalarReview.installedGuardRequired",
                 "Windows scalar-to-curve review reaches the actual ceiling guard")
    require_text(guard_h, "plan.reason, installedGuardRequired",
                 "strict Windows protection cannot use the unsupported-clamp exception")
    require_text(_p(ctx, "gpu_backend_apply_authoring.h"),
                 "apply_graphics_handoff_precheck(d, *review, why, whySize)",
                 "Windows reviews named handoffs even without exact VF edits")
    require_text(_p(ctx, "gpu_backend_graphics_handoff.h"),
                 "review.installedGuardRequired && !guardInstalled",
                 "Windows named release refuses without the required installed ceiling")
    require_order_in_operation(apply_cpp, "static bool apply_desired_settings_service(",
                 "if (!nvapi_verify_graphics_handoff(*desired, scalarReview))",
                 "bool replacesLockDomain =",
                 "both named APIs are verified before final clock handover")
    require_text(apply_cpp, "if (failCount == 0) nvapi_retire_graphics_handoff(*desired, scalarReview);",
                 "Windows retains outgoing recovery coverage until successful completion")
    require_text(apply_cpp, "apply_scalar_shift_submission_snapshot(scalarReview.outgoingReleased,",
                 "incoming scalar measurement starts after the outgoing control handoff")
    require_text(linux_mutation_cpp, "context->scalarReview.installedGuardRequired",
                 "Linux scalar-to-curve review reaches the actual ceiling phase")
    require_text(linux_ceiling_h, "plan.reason, installedGuardRequired",
                 "strict Linux protection cannot use the unsupported-clamp exception")
    require_text(linux_mutation_cpp, "scalar_curve_rollback_phases(context->scalarReview",
                 "a read-only scalar refusal cannot reset that untouched control during rollback")
    require_text(linux_mutation_cpp, "scalar_curve_finalize_write_evidence(context.scalarReview",
                 "Linux no-write refusals preserve accurate mutation evidence")
    require_text(apply_cpp, "apply_authoring_scalar_review_refusal(clockCeiling",
                 "Windows preserves untouched VF controls after a submission review refusal")
    require_order_in_operation(
        apply_cpp, "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "apply_curve_preservation_precheck(desired, result, resultSize)", "ApplyClockCeilingGuard clockCeiling",
        "memory curve preservation is proven before the first transition write")
    require_order_in_operation(
        apply_cpp, "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "curve_preservation_targets(*desired", "nvapi_set_mem_offset_precise(targetMemkHz",
        "exact preservation targets are prepared before the memory setter")
    require_text(apply_cpp, "if (exactCurveWrite) curveBatchOk = apply_curve_offsets_exact_hz(exactCurveTargetsHz",
                 "memory preservation uses exact raw control replay")
    require_text(apply_cpp, "hasLock ? 3 : 2, correctionDeadlineTickMs, originalCurveVoltUv,",
                 "exact control replay keeps the deadline and original voltage binding")
    require_text(apply_cpp, "curve_control_nonzero(originalCurveOffsets[ci], originalCurveExact, originalCurveOffsetsHz[ci])",
                 "half-kHz controls cannot disappear through a zero kHz preview")
    require_order_in_operation(
        _p(ctx, "linux_memory_curve_preservation.h"), "static bool linux_apply_memory_preserving_curve(",
        "nvapi_read_vf_snapshot(g, why, sizeof(why))", "nvml_set_clock_offset(g, NVML_CLOCK_MEM",
        "Linux captures fresh exact VF controls before the memory setter")
    require_text(linux_mutation_cpp, "return linux_apply_memory_preserving_curve(g, d, context->snapshot,",
                 "Linux memory phases preserve the current curve through the production helper")
    require_text(_p(ctx, "linux_backend_preflight.h"), "linux_memory_curve_precheck(g, d, snapshot, err, errSize)",
                 "Linux memory preservation has a zero-setter transaction preflight")
    require_text(_p(ctx, "linux_backend_rollback.h"),
                 "phaseMask & (LINUX_MUTATION_CURVE | LINUX_MUTATION_MEM_OFFSET)",
                 "a failed memory setter restores its potentially changed VF controls")

    require_order_in_operation(
        apply_cpp, "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "apply_clock_scalar_transition_precheck(desired, inheritedFlatten, result, resultSize)",
        "if (desired->resetOcBeforeApply) {",
        "unguardable scalar transitions are refused before baseline writes")
    require_order_in_operation(
        apply_cpp, "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "validate_advanced_clock_request(desired, result, resultSize)",
        "if (desired->resetOcBeforeApply) {",
        "advanced controls are checked before baseline writes")
    require_text(apply_cpp, "if (!apply_advanced_clock_transaction(desired,",
                 "advanced failure returns through the shared recovery boundary")
    require_text(apply_cpp, "apply_recover_clock_failure(clockCeiling, failureDetails, result, resultSize);",
                 "advanced failure invokes protected core recovery")

    # One decision, shared. Two independent copies would drift, and the drift
    # would be invisible until a platform-specific TDR report.
    require_text(policy_h, "static inline ApplyClockCeilingPlan apply_clock_ceiling_plan(",
                 "the transition-ceiling decision exists exactly once")
    require_text(policy_h, "const bool memoryProtection = memoryMayDropFlatten && !resetsToStock;",
                 "memory-drop-flatten protection never overrides resetting full profile switches")
    require_text(policy_h, "plan.symmetricFallbackAllowed = incomingLock && lockMode == LOCK_MODE_HARD;",
                 "HARD lock requests retain symmetric fallback even when memory is written")
    require_text(apply_cpp, "const bool memoryMayDropFlatten = !desired->resetOcBeforeApply && !releasesCurveCeiling &&",
                 "Windows only flags memoryMayDropFlatten on non-resetting memory writes")
    require_text(linux_ceiling_h, "linux_outgoing_curve_has_negative_offsets(g)",
                 "Linux detects live flattened/negative curves even without committed intent")
    require_text(linux_ceiling_h, "const bool memoryMayDropFlatten = !resetsToStock && d->hasMemOffset && outgoingFlatten;",
                 "Linux scopes memoryMayDropFlatten to non-resetting memory writes over flattened/negative curves")
    require_text(policy_h, "static inline bool apply_clock_ceiling_release_on_abandon(",
                 "the abandoned-clamp rule is named rather than open-coded")

    # Windows: the guard must exist, must be armed on BOTH paths into the first
    # hardware write, and must be adopted by the final lock step in both modes.
    require_text(guard_h, "struct ApplyClockCeilingGuard",
                 "the Windows apply owns a scope-bound transition clamp")
    require_text(apply_cpp, "ApplyClockCeilingGuard clockCeiling(desired, releasesCurveCeiling,",
                 "the Windows apply declares the clamp before its first write")
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "clockCeiling.arm();",
        "if (!reset_oc_before_gui_apply(",
        "the clamp is armed BEFORE reset-to-stock drops the old ceiling")
    # CT-01.  Arming used to return void, so a driver that refused the clamp let
    # the apply walk straight into reset-to-stock and the curve batch with no
    # protection -- the uncapped sequence this whole mechanism exists to
    # prevent.  A REQUIRED protection that could not be installed is now a
    # refusal before any mutation.
    require_text(policy_h,
                 "static inline bool apply_clock_ceiling_transition_must_refuse(",
                 "whether an unprotectable transition must be refused is one "
                 "named rule, not an open-coded log line")
    require_text(guard_h, "ApplyClockCeilingArmResult arm() {",
                 "arming reports what actually happened instead of returning void")
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "if (clockCeiling.must_refuse_transition()) {",
        "if (!reset_oc_before_gui_apply(",
        "an unprotectable transition is refused BEFORE reset-to-stock runs")
    require_text(apply_cpp,
                 "clockCeiling.adopt(\"released with the locked-clock domain\");",
                 "a non-HARD apply hands the clamp to the locked-clock release")
    # CT-02.  That release used to be unconditional on anything except the lock
    # mode, so a FLATTEN whose tail failed verification uncapped a partially
    # written curve -- the shape of the 2026-09-13 incident.  It is now gated on
    # the curve having verified, and the failing branch retains the clamp.
    require_text(apply_cpp,
                 "const bool curveStateProvenSafe = failCount == 0 && curveRequestOk;",
                 "the locked-clock release is conditional on a verified curve")
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "const bool curveStateProvenSafe = failCount == 0 && curveRequestOk;",
        "clockCeiling.adopt(\"released with the locked-clock domain\");",
        "the verified-curve test precedes the release it guards")
    # The curve verdict has to OUTLIVE the batch scope for that test to be
    # possible at all; it used to be declared inside the curve-write block.
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "bool curveRequestOk = true;",
        "if (curveBatchNeeded && (curveRequest || memApplied)) {",
        "the curve verdict is declared OUTSIDE the curve-write block, so the "
        "locked-clock release at the end of the apply can still consult it")
    # CT-02, the other half: an explicitly requested lock point this GPU cannot
    # resolve is refused up front rather than silently applied unlocked.
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "is not available on this",
                 "an unresolvable explicit lock anchor is refused before any write")
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "low-voltage floor (%d MHz); writes there are clamped back to the",
                 "a flat-floor lock anchor is refused by name before any write")
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "if (!apply_curve_plan_anchor_is_writable(desired, result, resultSize)) return apply_refused_as_impossible();",
        "ApplyClockCeilingGuard clockCeiling(desired, releasesCurveCeiling,",
        "the writable-anchor refusal precedes the transition clamp")
    # The Linux daemon refuses a proven curve-plan failure before its
    # transaction can run any phase.
    require_order_in_operation(
        linux_mutation_cpp,
        "LinuxMutationResult linux_backend_apply(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,",
        "const CurvePlanResult plan = linux_backend_curve_plan(g, planned,",
        "LinuxMutationResult mutation = linux_execute_transaction(",
        "the Linux curve plan runs before the transaction's first phase")
    require_text(apply_cpp,
                 "clockCeiling.adopt(\"re-asserted as the final hard pin\");",
                 "a HARD apply re-asserts the clamp as the authoritative pin")
    require_text(apply_cpp,
                 "clockCeiling.retain(\"final hard pin was refused by NVML\");",
                 "a refused final pin keeps the clamp instead of uncapping the "
                 "curve the apply just raised")
    require_text(guard_h, "apply curve peak after batch:",
                 "the apply logs the peak the written curve reaches")
    require_text(apply_cpp, "apply_log_curve_peak_after_batch(clockCeiling,",
                 "the apply calls the peak diagnostic after its curve batch")

    # The clock witness. Without it a test run can only report "nothing
    # crashed", which the pre-fix code also did most of the time -- and the
    # 2026-09-13 post-fix run turned out to have been idle, which was only
    # discoverable afterwards by inferring load from fan telemetry.
    witness_h = _p(ctx, "apply_clock_witness.h")
    require_text(policy_h, "static inline ApplyClockWitnessVerdict apply_clock_witness_verdict(",
                 "the held/exceeded verdict is one shared pure rule")
    require_text(policy_h, "static inline bool apply_clock_witness_load_is_meaningful(",
                 "the log states whether the run carried enough load to mean anything")
    require_text(witness_h, "struct ApplyClockWitnessScope",
                 "the witness is scope-bound so no apply exit leaves it armed")
    require_text(witness_h, "apply_clock_witness_verdict(",
                 "the Windows verdict line uses the shared rule")
    require_text(policy_h,
                 "static inline bool apply_clock_witness_counts_toward_verdict(",
                 "which samples the verdict may judge is a named rule")
    require_text(witness_h,
                 "apply_clock_witness_counts_toward_verdict(w->clampArmed,",
                 "a sample taken before the clamp was armed, or in the same "
                 "instant as the arming write, cannot be judged against a "
                 "ceiling that was not yet in force")
    require_text(witness_h, "static void apply_clock_witness_record_at_arming(",
                 "the arming-instant sample has its own named entry point rather "
                 "than a bool at the call site")
    require_text(guard_h, 'apply_clock_witness_record_at_arming("ceiling armed")',
                 "the guard records its arming sample through the unjudged path")
    require_text(apply_cpp, "ApplyClockWitnessScope clockWitness(",
                 "the apply opens a clock witness for its whole duration")
    require_text(apply_cpp, 'apply_clock_witness_record("post-curve-batch (pre-lock)");',
                 "the apply samples the live clock at the instant that used to be "
                 "uncapped -- the curve is raised and the lock has not run")
    require_text(_p(ctx, "gpu_backend_snapshot.h"), 'apply_clock_witness_poll("curve settle");',
                 "the settle loop samples the middle of the post-curve window, not "
                 "only its two ends")
    # The witness must never grow a sampling thread: a concurrent NVML reader
    # alongside an in-flight NvAPI VF write is the exact class of racy behaviour
    # under investigation here.
    forbid_text(witness_h, "CreateThread",
                "the clock witness never samples from another thread")
    require_text(linux_ceiling_h, "static void linux_apply_log_clock_witness(",
                 "Linux records the same witness line")
    require_text(linux_ceiling_h, "apply_clock_witness_verdict(",
                 "Linux uses the shared verdict rule rather than its own comparison")

    # The sibling transient: power must not bounce through the board default.
    require_text(reset_cpp, "power_reset_before_apply_target_pct(",
                 "reset-before-apply writes the apply's own power target")
    forbid_text(reset_cpp, "nvapi_set_power_limit(POWER_LIMIT_DEFAULT_PCT)",
                "reset-before-apply never routes an owned power target through "
                "the board default first")

    # A rollback returns every other control to stock, so a locked-clock clamp
    # left standing behind that is an invisible cap -- WHEN the resets worked.
    # CT-04: when they did not, releasing hands the user a raised curve with
    # nothing holding it down, which is strictly worse.  The old LOCK_MODE_HARD
    # gate stays forbidden (it missed the FLATTEN transition clamp entirely);
    # what replaces it is a verified-recovery gate, not an unconditional release.
    rollback_h = _p(ctx, "main_gpu_rollback.h")
    forbid_text(rollback_h,
                "if (g_nvml_api.resetGpuLockedClocks && g_app.lockMode == LOCK_MODE_HARD)",
                "rollback must not gate the release on HARD mode, which misses "
                "a transition clamp armed for a FLATTEN request")
    require_text(policy_h, "static inline bool apply_recovery_permits_release(",
                 "when a restriction may be lifted after recovery is one named rule")
    require_text(rollback_h, "if (!apply_recovery_permits_release(recovery)) {",
                 "rollback keeps the restriction when it cannot prove stock")

    # Linux: same contract, expressed in the pure phase order.
    require_text(transaction_h, "LINUX_MUTATION_LOCK_CEILING",
                 "Linux has a dedicated transition-ceiling phase")
    require_text(transaction_h,
                 "LINUX_MUTATION_LOCK_CEILING,\n        LINUX_MUTATION_RESET_BASELINE,",
                 "the Linux ceiling phase runs before the reset baseline")
    require_text(linux_ceiling_h, "static ApplyClockCeilingPlan linux_apply_clock_ceiling_plan(",
                 "Linux derives its ceiling from the shared policy")
    require_text(linux_ceiling_h, "static bool linux_apply_arm_transition_ceiling(",
                 "Linux names the ceiling-arming step once")
    require_text(linux_mutation_cpp, "case LINUX_MUTATION_LOCK_CEILING:",
                 "the Linux transaction implements the ceiling phase")
    require_text(linux_ceiling_h,
                 "static bool linux_apply_reset_baseline_locked_clocks(",
                 "the Linux reset baseline does not release a clamp it is "
                 "supposed to be running under")
    require_text(_p(ctx, "linux_apply_baseline.h"),
                 "if (!linux_apply_reset_baseline_locked_clocks(g, t, d)) return false;",
                 "the Linux reset baseline routes locked clocks through the "
                 "ceiling-aware rule")
    forbid_text(_p(ctx, "linux_apply_baseline.h"), "NVML_CLOCK_MEM",
                "Apply baseline preparation never resets unrelated memory")
    submission_h = _p(ctx, "linux_apply_graphics_submission.h")
    require_text(linux_mutation_cpp, "linux_apply_graphics_baseline(context)",
                 "the real Apply baseline uses the tested named-control handoff")
    require_text(linux_mutation_cpp, "linux_apply_post_reset_modeled_review(context)",
                 "the real Apply baseline reviews modeled transition protection right after reset")
    require_text(submission_h, "linux_apply_reset_baseline(g, *context->ceiling, &baseline)",
                 "named handoff still executes the graphics-only baseline")
    require_text(submission_h, "linux_release_graphics_handoff(g, d, review, context->ceiling->armed)",
                 "outgoing named controls require the actual installed protection")
    require_text(linux_mutation_cpp, "return linux_apply_graphics_finish(context);",
                 "final clock handover verifies both named controls")
    require_text(submission_h, "linux_verify_graphics_handoff(context->gpu, context->desired, context->scalarReview)",
                 "a later VF write cannot revive an outgoing named control before unlock")
    # CT-01 on Linux: the phase body used to `return true` on every path,
    # including the one where both clamp forms were refused.
    require_text(linux_ceiling_h,
                 "const bool refuse = apply_clock_ceiling_transition_must_refuse(",
                 "the Linux phase asks the shared rule whether to refuse rather "
                 "than deciding on its own")
    require_text(linux_ceiling_h, "return !refuse;",
                 "a refused REQUIRED Linux clamp fails its phase")
    # The phase must also be SCHEDULED when protection is required: gating the
    # request on `.arm` alone meant a GPU with no locked-clock control simply
    # omitted the phase, so the refusal inside it could never run.
    require_text(linux_mutation_cpp,
                 "if (ceilingPlan.arm || ceilingPlan.required || scalarReview.installedGuardRequired || scalarReview.modeledCeiling.required)",
                 "the Linux ceiling phase is scheduled for required protection and named handoffs")
    # CT-07: the witness used to pass the PLAN's arm flag as evidence that the
    # clamp was installed, so a refused clamp still printed HELD.
    require_text(linux_ceiling_h, "bool armed = t.armed;",
                 "the Linux witness reads the flag the arming call actually set")
    forbid_text(linux_ceiling_h,
                "apply_clock_witness_verdict(ceiling.arm, ceiling.arm,",
                "a planned clamp is not evidence of an armed one")
    linux_rollback_h = _p(ctx, "linux_backend_rollback.h")
    require_text(linux_rollback_h,
                 "if (phaseMask & clockPhases) {",
                 "Linux rollback accounts for a transition clamp it armed")
    # CT-07.  It must not release that clamp over a curve it just restored and
    # cannot vouch for -- in particular an outgoing HARD profile, whose raw VF
    # tail is safe only because of its pin.
    require_text(linux_rollback_h, "linux_snapshot_curve_needs_a_pin(t, snapshot)",
                 "Linux rollback keeps the restriction when the restored curve "
                 "needs a pin to be safe")
    require_text(linux_ceiling_h, "static void linux_apply_ceiling_note_outgoing(",
                 "what the Linux transaction is leaving is recorded at entry, "
                 "not inferred from a snapshot full of positive offsets")
    # One explicit transaction value per apply/reset, owned by the caller and
    # also handed to the rollback of a failed commit.
    _forbid_linux_ceiling_ambient_state(ctx)
    require_text(_p(ctx, "linux_apply_ceiling_transaction.h"),
                 "struct LinuxApplyCeilingTransaction {",
                 "Linux apply-ceiling state is one explicit per-transaction value")
    require_text(linux_ceiling_h, "t = LinuxApplyCeilingTransaction{};",
                 "a Linux transaction starts from a clean ceiling value")
    require_order_in_operation(
        linux_mutation_cpp, "LinuxMutationResult linux_backend_apply(",
        "linux_apply_ceiling_begin(ceiling, previousIntent);",
        "linux_backend_capture_snapshot(g, &snapshot",
        "a Linux apply resets its ceiling transaction before any read or phase")
    require_order_in_operation(
        _p(ctx, "linux_backend_reset.h"), "LinuxMutationResult linux_backend_reset(",
        "linux_apply_ceiling_begin(ceiling, nullptr);",
        "linux_reset_capture_rollback_ceiling(g, ceiling, previous);",
        "a Linux Reset resets its ceiling transaction before capturing the rollback bound")
    restore = "linux_backend_restore_snapshot(&ctl.gpu, ceiling, &before,"
    _require_transaction_spans_rollback(
        ctx, "linux_daemon.cpp", "case SERVICE_CMD_APPLY: {", "case SERVICE_CMD_RESET: {",
        "linux_backend_apply(&ctl.gpu, ceiling,", restore,
        "a failed Linux Apply commit rolls back with the transaction it is undoing")
    _require_transaction_spans_rollback(
        ctx, "linux_daemon.cpp", "case SERVICE_CMD_RESET: {", "        default:",
        "linux_backend_reset(&ctl.gpu, ceiling,", restore,
        "a failed Linux Reset commit rolls back with the transaction it is undoing")
    _require_transaction_spans_rollback(
        ctx, "linux_auto_restore_runtime.h", "static LinuxAutoRestoreOutcome daemon_automatic_restore_write(",
        "\n}\n", "linux_backend_apply(&ctl.gpu, ceiling,",
        "&ctl.gpu, ceiling, &before, mutation.attemptedPhases,",
        "a failed unattended commit rolls back with its own transaction")

    forbid_text(guard_h, "bool ok = nvml_reset_gpu_locked_clocks(detail, sizeof(detail));",
                "scope destruction cannot release unverified protection")
    require_text(apply_cpp, "return apply_recover_clock_failure(clockCeiling, result, result, resultSize);",
                 "baseline failure reaches guarded recovery")
    require_text(linux_mutation_cpp, "linux_apply_clock_ceiling_plan(g, ceiling, d, previousIntent)",
                 "Linux plans protection from the actual previous intent")
    require_text(linux_mutation_cpp, "linux_apply_arm_transition_ceiling(g, *context->ceiling, d, context->previousIntent, context->scalarReview.installedGuardRequired, &context->scalarReview.modeledCeiling)",
                 "Linux arming receives the previous intent too")
    require_text(linux_mutation_cpp,
                 "if (d->hasLock || (requested & LINUX_MUTATION_LOCK_CEILING) || scalarReview.outgoingSurface || scalarReview.deferredModeledCheck)",
                 "temporary protection and named handoffs always receive final verification")
    forbid_text(linux_rollback_h, "g->nvml.resetGpuLockedClocks(g->nvmlDevice);",
                "uncertain Linux rollback cannot erase clock protection")
    require_text(reset_cpp, "0, 0, ownsXbar, ownsMsvdd)",
                 "baseline preserves independently unowned XBAR siblings")

    require_text(rollback_h, "reset_core_clock_controls(vf_curve_global_gpu_offset_supported() &&",
                 "rollback retains backend-aware reset sequencing")
    require_text(rollback_h, "!g_app.gpuOffsetOwnedSurface && !g_app.gpuOffsetUncertainSurface && !g_app.gpuOffsetRecoverySurfaces, true,",
                 "named scalar state requires its own verified reset even on VF-global backends")
    require_text(rollback_h, "return nvapi_reset_graphics_scalar_controls(false);",
                 "rollback repairs the selected graphics scalar before resetting the curve")
    require_text(reset_cpp, "if (desired && (desired->hasGpuOffset || preparedOutgoing) &&",
                 "baseline reset uses the requested or durably prepared outgoing graphics API")
    require_order_in_operation(reset_cpp, "static bool reset_oc_before_gui_apply(",
                               "nvapi_set_gpu_offset_precise(0, namedSurface, true)",
                               "if (!apply_curve_offsets_verified(resetOffsets, resetMask, 2))",
                               "a named GPU-offset reset precedes the VF reset")

    # The 2026-09-17 under-load profile switch (profile 3 -> 4 at 99% util).
    # Nothing here is about the ceiling itself -- it armed correctly and held
    # every sample -- but the apply that ran underneath it failed in a way that
    # ended in a driver recovery, so the rules live beside the other ordering
    # gates rather than in build.py.
    #
    # Profile 4 stores its curve as `base_plus_gpu_offset`: point 70 is the
    # stock base (2322 MHz) plus the request's own +475 MHz component. Loading
    # the profile reconstructs 2797 MHz from the base captured when the profile
    # was SAVED. Under load the driver reports that point's stock base one whole
    # VF bin higher, so the same correct +475000 kHz offset reads back as 2827
    # MHz -- a 30 MHz "miss" against a number no user ever typed.
    verify_h = _p(ctx, "gpu_backend_apply_verify.h")
    targets_h = _p(ctx, "gpu_backend_apply_targets.h")
    diagnostics_cpp = _p(ctx, "main_diagnostics.cpp")
    service_host_cpp = _p(ctx, "main_service_host.cpp")

    # Such a point carries OFFSET intent, in either offset routing.
    require_text(verify_h, "desired->curvePointFromGpuOffset[ci]",
                 "verification separates projected points from typed absolutes, PER POINT")
    require_text(verify_h, "curve_point_offset_is_intent(explicitMask[ci], fromOffset, selective)",
                 "projected points take the offset branch whichever routing applies")
    require_text(_p(ctx, "curve_point_offset_policy.h"),
                 "return !explicitPoint && (selectiveBatch || fromGpuOffset);",
                 "offset authority: every non-typed point under the selective batch or "
                 "with offset provenance holds its offset")
    # The correction loop asks the SAME question as verification.  When it did
    # not, a selective-batch point the request never contained was chased to its
    # projected MHz after a cold-boot base shift and then failed verification
    # for holding the very offset the correction had just written.
    correction_policy_h = _p(ctx, "apply_correction_policy.h")
    require_text(correction_policy_h, "apply_correction_point_offset_is_intent(q, ci)",
                 "the correction plan and classification use the verification predicate")
    require_text(correction_policy_h, "want.gpuOffsetComponentKHz = q.targetOffsetKHz[ci];",
                 "an offset-intent correction writes the build's own target offset")
    require_text(apply_cpp, "correction.targetOffsetKHz = targetCurveOffsets;",
                 "the correction is steered by the offsets verification compares against")
    require_text(apply_cpp, "apply_bind_correction_curve_intent(&correction, &verifyDesired,",
                 "the correction binds the verification request's exact point intent")
    require_text(_p(ctx, "gpu_backend_apply_correction.h"),
                 "offset[ci] = gc_bool8_from_bool(desired->curvePointCaptured[ci] ||",
                 "captured offsets and projections both retain offset authority in correction")
    require_text(_p(ctx, "gpu_backend_apply_correction.h"), "correction->fromGpuOffset = offset;",
                 "correction consumes the bound offset predicates")
    diagnostics_h = _p(ctx, "gpu_backend_apply_diagnostics.h")
    require_text(diagnostics_h, "curve_point_offset_is_intent(explicitMask[ci],",
                 "post-apply diagnostics judge points with the verification predicate")
    require_text(diagnostics_h, "curve_point_shortfall_mhz(offsetIntent,",
                 "SHORTFALL judges an offset-intent point by its missing offset, not a stale preview")
    forbid_text(diagnostics_h, "if (selective && !isTail && !explicitMask[ci]) {",
                "no private copy of the offset-intent predicate in the diagnostics")
    # Preserve the established component contract. Composition between NVML
    # graphics offsets and VF deltas needs measured hardware evidence before
    # introducing compensation into targets or live-base calculations.
    require_text(_p(ctx, "curve_point_offset_policy.h"),
                 "return (long long)r->gpuOffsetComponentKHz;",
                 "an offset-intent point retains its full requested component")
    for path in (_p(ctx, "curve_point_offset_policy.h"), targets_h, apply_cpp,
                 _p(ctx, "gpu_backend_apply_lock_pretail.h")):
        forbid_text(path, "scalarGpuOffsetKHz",
                    "no unmeasured NVML scalar compensation in curve targets")
        forbid_text(path, "curve_point_scalar_gpu_offset_khz",
                    "no assumed scalar subtraction from live VF readbacks")
    require_text(apply_cpp, "curve targets: offsetContract=%s",
                 "the apply logs its offset contract and routing")
    # NVML/VF composition is measured, never assumed: a provenance point on the
    # separate NVML route loses only the per-point shift the apply's own NVML
    # write produced between an NVML-free sample and the post-write sample,
    # bounded so a positive offset can never be raised.
    require_text(apply_cpp, "const bool scalarBeforeKnownZero = desired->resetOcBeforeApply && desired->hasGpuOffset &&",
                 "the NVML-free sample is trusted only after a reset that owned the GPU-offset domain")
    require_text(apply_cpp, "provenanceShiftMeasured ? provenanceScalarShiftKHz : nullptr,\n"
                 "            &targetBuildFailure, outgoingOwnedFlattenCi)) {",
                 "the target build receives the measured shift only when it was measurable")
    require_text(targets_h, "if (projected && provenanceScalarShiftKHz)",
                 "only provenance points are compensated by the measured shift")
    require_text(targets_h,
                 "const bool projected = desired_curve_point_kind(desired, ci) == DESIRED_CURVE_PROJECTED;",
                 "captured offsets never inherit graphics-scalar shift compensation")
    require_text(targets_h, "const long long bounded = curve_point_bounded_scalar_shift_khz(",
                 "the measured shift is bounded by the written NVML offset")
    shift_h = _p(ctx, "gpu_backend_apply_scalar_shift.h")
    require_text(apply_cpp, "if (!apply_resolve_provenance_scalar_shift(desired,",
                 "a live scalar requires fresh or retained shift evidence before target building")
    require_text(shift_h, "g_applyScalarShiftEvidence.copy(scalarKHz, curve, required, shiftOut, &first)",
                 "same-scalar measurement reuse proves the voltage topology and requested point coverage")
    require_order_in_operation(
        apply_cpp, "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "apply_scalar_shift_precheck_before_writes(desired,", "if (desired->resetOcBeforeApply) {",
        "missing retained measurement is refused before any baseline reset or clock write")
    require_order_in_operation(
        _p(ctx, "gpu_backend_apply_scalar_shift_runtime.h"),
        "static bool apply_scalar_shift_precheck_before_writes(",
        "read_live_curve_snapshot_settled(1, 0, &offsetsOk)",
        "apply_provenance_scalar_shift_precheck(desired,",
        "retained evidence is checked against a fresh VF snapshot")
    for function in ("static void close_nvapi() {", "static void reset_gpu_runtime_selection() {",
                     "static bool nvapi_enum_gpu() {"):
        require_text(_p(ctx, "gpu_backend.cpp"), function + "\n    g_applyScalarShiftEvidence.clear();",
                     "GPU session changes invalidate retained NVML composition evidence")
    require_order_in_operation(
        _p(ctx, "gpu_backend.cpp"), "static bool nvapi_set_gpu_offset(int offsetkHz, bool forceWrite, const DesiredSettings* releases)",
        "g_applyScalarShiftEvidence.clear();", "bool ok = nvml_set_clock_offset_domain(",
        "a scalar write invalidates old measurement evidence before reaching the driver")
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "const auto preScalar = apply_scalar_shift_submission_snapshot(scalarReview.outgoingReleased,",
        ": nvapi_set_gpu_offset(targetGpuOffsetkHz, false, desired)) {",
        "the incoming scalar sample follows handback and precedes the new NVML write")
    # The deferral is only temporary if field logs can answer it: the apply
    # logs NVML/VF composition evidence on the separate NVML route.
    require_text(apply_cpp, "apply_log_nvml_composition_evidence(desired, offsetInVfTable,",
                 "the apply logs NVML/VF composition evidence after the final readback")
    # The pre-tail refusal and the post-correction flat-tail check judge a
    # provenance point where its offset puts it over today's base, like an
    # unrequested neighbour -- not by its stored projection.
    pretail_policy_h = _p(ctx, "apply_lock_pretail_policy.h")
    require_text(pretail_policy_h,
                 "requestHasPoint[ci] && requestPointFromOffset[ci] != 0;",
                 "the pre-tail check treats exactly the provenance points as offset intent")
    # A base derived from a curve still carrying the outgoing profile's offsets
    # is an estimate: the pre-reset check refuses a provenance point only when
    # its stored MHz agrees (field: every profile switch refused on Blackwell).
    require_text(pretail_policy_h,
                 "offsetIntent && provenanceMode == APPLY_LOCK_PRETAIL_PROVENANCE_AGREEMENT",
                 "the pre-reset pre-tail check needs both estimates to refuse a provenance point")
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "route.provenance = apply_lock_pretail_provenance_mode(\n"
                 "        offsetInVfTable,\n"
                 "        route.evidence == CURVE_PLAN_EVIDENCE_UNSHAPED_LIVE);",
                 "the pre-reset pre-tail check uses agreement on shaped curves and live-base on proven unshaped stock")
    require_text(apply_cpp,
                 "apply_lock_pretail_provenance_mode(offsetInVfTable,\n"
                 "                                               desired->resetOcBeforeApply != 0);",
                 "the backstop uses the live base only after a reset cleared every offset")
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "if (!nvapi_read_curve() || !nvapi_read_offsets()) {",
                 "the pre-reset base reads frequencies and offsets from the same moment")
    # Both pre-tail checks run through the shared curve planner, which reads
    # the request's own per-point provenance and derives each base from the
    # programmed VF offsets read with the curve.
    plan_h = _p(ctx, "curve_feasibility_plan.h")
    require_text(plan_h, "const bool fromOffset = requested && d->curvePointFromGpuOffset[ci] != 0;",
                 "the planner's pre-tail check reads per-point provenance")
    require_text(plan_h, "baseHz[ci] = curve_plan_base_hz(in, ci);",
                 "the planner derives each physical baseline from its matching sample")
    require_text(plan_h, "const bool proven = offsetIntent || baselineProves;",
                 "explicit point range bounds are never hidden behind one-bin frequency quantization")
    require_text(plan_h, "issue.proven = baselineProves;",
                 "anchor range bounds are never hidden behind one-bin frequency quantization")
    require_text(apply_cpp, "apply_format_curve_target_build_failure(targetBuildFailure, originalCurveVoltUv,",
                 "target-builder failures format physical range diagnostics instead of a generic error")
    precision_h = _p(ctx, "curve_plan_precision.h")
    require_text(precision_h, "in.frequencyHz[ci] - in.programmedOffsetsHz[ci]",
                 "the exact baseline subtracts exact programmed offsets")
    require_text(precision_h,
                 "((long long)in.curve[ci].freq_kHz - in.programmedOffsetsKHz[ci]) * 1000",
                 "legacy baselines preserve the established VF-offset derivation")
    require_text(precision_h, "in.programmedOffsetsHz[i] / 1000 != in.programmedOffsetsKHz[i]",
                 "exact samples must agree with the corresponding display projection")
    require_text(apply_cpp, "? apply_curve_correction_exact_hz(verifyDesired, correctedCurveOffsets,",
                 "exact VF correction passes retain captured Hz authority")
    require_text(_p(ctx, "gpu_backend_exact_curve.h"),
                 "curve_preservation_targets(desired, mask, lockTail, targetsKhz,",
                 "exact correction overlays authoritative controls before the driver write")
    authoring_h = _p(ctx, "gpu_backend_apply_authoring.h")
    require_text(apply_cpp, "exactCurveTargetsHz[ci] = authoringTargets.offsetHz[ci];",
                 "the Windows initial batch consumes authoritative Hz targets")
    require_text(apply_cpp, "if (authoringCurveWrite) return apply_verify_authoring_curve_targets(authoringTargets,",
                 "authoring readback uses exact frequency and fixed-control semantics")
    require_text(apply_cpp, "if (!curveRequestOk && !authoringCurveWrite) {",
                 "authoring correction cannot rewrite precise intent through the legacy MHz classifier")
    require_order_in_operation(authoring_h, "static bool apply_build_authoring_curve_targets(",
                               "curve_plan_evaluate(in)", "windows_build_authoring_curve_targets(in,",
                               "every authoring target build rechecks full feasibility")
    require_text(authoring_h, "windows_authoring_curve_shape_matches(*original, next)",
                 "corrections retain the reviewed write set and fixed controls")
    require_text(authoring_h, "desired.hasLock ? 3 : 2, deadline, next.voltageUv, policy);",
                 "exact corrections keep the deadline and destination voltage precondition")
    require_order_in_operation(authoring_h, "static bool apply_correct_authoring_curve_targets(",
                               "if (policy == VF_WRITE_SINGLE_BATCH)", "apply_run_correction_loop(",
                               "a single-batch submission cannot enter a later correction strategy")
    require_text(apply_cpp, "authoringCurveWrite ? authoringWritePolicy : VF_WRITE_EXISTING_STRATEGY);",
                 "authoring curve submission carries its transaction write policy")
    require_text(_p(ctx, "vf_exact_control_write.h"), "r.strategyRestricted = r.firstCi >= 0;",
                 "the exact writer reports a mismatch when further writes are prohibited")
    require_order_in_operation(apply_cpp, "static bool apply_desired_settings_service(const DesiredSettings* desired",
                               "apply_authoring_precheck_before_writes(desired,", "clockCeiling.arm();",
                               "bound exact target preflight runs before the first transition setter")
    require_text(apply_cpp, "offsetRouting = windows_graphics_offset_route(*desired, offsetRouting);",
                 "sub-MHz and explicit-zero graphics requests keep their reviewed route")
    require_text(apply_cpp, "? nvapi_set_gpu_offset_precise_checked(desired_graphics_hz(*desired), desired_named_graphics_surface(*desired),",
                 "named graphics writes retain physical units and their selected surface")
    require_order_in_operation(_p(ctx, "gpu_backend_graphics_offset.h"), "static bool nvapi_write_named_gpu_offset(",
                               "g_app.gpuOffsetUncertainSurface = surface;", "nvml_exact_clock_write(g_nvml_api,",
                               "a failed named scalar records its repair surface before mutation")
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "in.desired = desired;",
                 "the pre-reset plan judges the request itself")
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "apply_curve_plan_lock_mode(desired), g_app.curve, g_app.freqOffsets,",
                 "the pre-reset plan reads frequencies and offsets from the same read")
    require_text(apply_cpp, "originalCurveOffsets, originalCurveVoltUv, pretailProvenance,",
                 "the post-reset plan uses the apply's own post-reset originals")
    require_text(pretail_policy_h,
                 "const bool offsetIntent = provenanceMode != APPLY_LOCK_PRETAIL_PROVENANCE_STORED &&",
                 "live-base provenance projection is confined to the VF-table route")
    require_text(pretail_policy_h,
                 "if (!offsetInVfTable) return APPLY_LOCK_PRETAIL_PROVENANCE_STORED;",
                 "the separate NVML route keeps the stored MHz")
    require_text(_p(ctx, "curve_point_offset_policy.h"),
                 "static inline bool curve_point_gpu_offset_request_in_range(",
                 "one helper compares a requested GPU offset with its reported range")
    require_text(_p(ctx, "curve_point_offset_policy.h"),
                 "static inline bool curve_point_apply_uses_vf_table_offset(",
                 "shared helper decides the effective GPU-offset route, including a retained scalar")
    require_text(_p(ctx, "curve_point_offset_policy.h"),
                 "static inline CurveOffsetRoutingPlan curve_point_plan_gpu_offset_routing(",
                 "shared helper plans uniform and selective GPU offset routing across families")
    require_text(_p(ctx, "curve_point_offset_policy.h"),
                 "if (currentAppliedGpuOffsetMHz != 0 &&\n"
                 "        currentActiveExcludeLowCount <= 0) return false;",
                 "a sparse request keeps a retained uniform NVML offset on its separate route")
    # Out-of-range GPU offsets are refusals, not a failed write followed by a
    # recovery.  The check has to precede reset-before-apply, which can write.
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired",
        "curve_point_gpu_offset_request_in_range(",
        "if (!reset_oc_before_gui_apply(",
        "the GPU-offset range refusal precedes reset-before-apply")
    require_text(apply_cpp, "REFUSED before any write -- GPU offset",
                 "the out-of-range GPU-offset refusal is explicit in the log")
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "const bool offsetInVfTable = curve_point_apply_uses_vf_table_offset(",
                 "the pre-reset pre-tail check computes the effective offset route")
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "currentAppliedMHz, currentActiveExclude);",
                 "the pre-reset pre-tail check supplies the retained offset route")
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "route.evidence, route.provenance, true, route.excludeLow, componentKHz, componentHz);",
                 "the pre-reset plan supplies the VF-table routing")
    # The GUI's "Prepare compatible curve" judges a draft with the very input
    # the service's pre-write check builds, not a parallel approximation.
    require_text(_p(ctx, "gpu_backend_apply_lock_pretail.h"),
                 "apply_curve_plan_pre_write_input(desired, route, componentKHz, componentHz));",
                 "the pre-reset plan uses the shared pre-write input builder")
    require_text(_p(ctx, "ui_curve_prepare.cpp"),
                 "apply_curve_plan_pre_write_input(desired, route, componentKHz, componentHz);",
                 "the GUI's prefix repair plans with the shared pre-write input builder")
    # Accepting a repair changes only the editor draft: the GUI decides before
    # queueing anything, and the prepare code never reaches a writer.
    ui_apply_cpp = _p(ctx, "ui_main_apply_dispatch.h")
    require_order_in_operation(
        ui_apply_cpp,
        "static void apply_changes()",
        "if (gui_curve_prepare_intercept_apply(&desired)) return;",
        "if (!gui_mutation_queue_apply(&desired, true, SERVICE_APPLY_ORIGIN_GUI,",
        "the GUI's prefix repair offer precedes queueing the apply")
    for writer in ("gui_mutation_queue_", "apply_desired_settings", "nvapi_",
                   "nvml_", "service_request_"):
        forbid_text(_p(ctx, "ui_curve_prepare.cpp"), writer,
                    "Prepare compatible curve changes only the editor draft")
    require_text(apply_cpp,
                 "const bool offsetInVfTable = desired->authoring.graphicsPrecise",
                 "reviewed graphics routing keeps its explicit destination surface")
    require_text(apply_cpp,
                 "DESIRED_GRAPHICS_VF_COMPONENT : curve_point_apply_uses_vf_table_offset(",
                 "legacy requests keep the existing VF-table route decision")
    require_text(apply_cpp,
                 "currentAppliedGpuOffsetMHz, currentActiveGpuOffsetExcludeLowCount);",
                 "the apply supplies the retained offset state to the route decision")
    require_text(apply_cpp, "originalCurveOffsets, originalCurveVoltUv, pretailProvenance,",
                 "the post-reset plan supplies the VF-table routing")
    require_text(apply_cpp, "offsetRouting = CurveOffsetRoutingPlan{};",
                 "a post-preflight range change cannot leave a live routing plan")
    require_text(_p(ctx, "curve_point_offset_policy.h"),
                 "if (requested && (!fromGpuOffset || !offsetInVfTable))",
                 "a separate-NVML-route stored lock retains its saved MHz")
    require_text(apply_cpp, "g_app.freqOffsets[lockCi], anchorComponentKHz,\n"
                 "                    anchorOffsetInVfTable);",
                 "stored-lock projection uses the request's VF-table routing")
    require_text(correction_policy_h,
                 "const unsigned int currentTarget = apply_correction_monotonic_target_mhz(q, rb, ci);",
                 "the flat-tail check judges offset-intent points by offset over the live base")
    require_text(correction_policy_h,
                 "if (q.offsetInVfTable && apply_correction_point_offset_is_intent(q, ci)) {",
                 "flat-tail live-base projection is confined to the VF-table route")
    require_text(apply_cpp, "correction.offsetInVfTable = offsetInVfTable;",
                 "the flat-tail check receives the request's VF-table routing")
    require_text(apply_cpp, "if (offsetRouting.zeroPriorScalarBeforeCurveBatch && !scalarReview.outgoingReleased) {",
                 "uniform-to-selective transitions clear the prior scalar once through its reviewed API")
    require_text(apply_cpp, "g_app.lastApplyUsedGpuOffset = offsetRouting.lastApplyUsedGpuOffset;",
                 "curve-batch completion preserves lastApplyUsedGpuOffset across uniform and selective routes")
    require_text(apply_cpp, "int violationCi = apply_correction_tail_monotonic_violation(correction,",
                 "the apply's flat-tail check reads the same request as the correction loop")
    # The boost tally feeding the outcome severity is taken on the final
    # readback with verification's quantity per point, not after the first
    # batch with offsets for everything.
    require_order_in_operation(apply_cpp, "static bool apply_desired_settings_service(const DesiredSettings* desired",
                               "curveRequestOk = loop.verified;", "const ApplyBoostTally boost = authoringCurveWrite",
                               "both boost tallies run after correction")
    require_text(apply_cpp, "? apply_authoring_curve_boost_tally(authoringTargets, lockMode, lockCi)",
                 "authoring boost tallies use exact targets")
    require_text(apply_cpp, ": apply_correction_boost_tally(correction, readback,",
                 "legacy boost tallies keep the tested policy")
    forbid_text(apply_cpp, "bool userRelevantPoint = (expectedOffsetkHz != 0) && (actualMHz >= 500);",
                "no first-batch boost tally judging typed points by offset")
    # Linux: a composed offset lives in the VF deltas, so a stale NVML
    # graphics offset from an earlier uniform-only apply is cleared in the
    # same transaction, and targets are rebuilt after any such clear.
    require_text(linux_mutation_cpp, "|| clearStaleGpuOffset || scalarReview.outgoingSurface)",
                 "a no-reset composed Linux apply schedules the stale NVML offset clear")
    require_text(submission_h, "context->composedGpuOffset ? 0 : d->gpuOffsetMHz)",
                 "the Linux GPU_OFFSET phase writes 0 for a composed offset")
    require_text(linux_mutation_cpp, "return linux_apply_graphics_submission(context);",
                 "the real scalar phase uses the tested named submission helper")
    require_text(submission_h, "if (desired_named_graphics_surface(*d)) return linux_apply_named_graphics_offset(g, d,",
                 "named Linux graphics scalars bypass legacy surface fallback")
    require_order_in_operation(linux_mutation_cpp,
                               "LinuxMutationResult linux_backend_apply(LinuxGpuState* g, LinuxApplyCeilingTransaction& ceiling,",
                               "linux_bind_graphics_snapshot(g, d, &snapshot,", "linux_backend_preflight(g, ceiling, d, &snapshot,",
                               "the named graphics rollback preimage is bound before transaction preflight")
    require_text(_p(ctx, "linux_apply_baseline.h"),
                 "namedSurface ? linux_write_named_graphics(g, namedSurface, 0)",
                 "baseline reset keeps the reviewed graphics scalar surface")
    require_text(_p(ctx, "linux_backend_rollback.h"),
                 "snapshot->gpuOffsetExact ? snapshot->gpuOffsetSurface : 0",
                 "rollback restores exact graphics controls through their original surface")
    require_text(linux_mutation_cpp, "if (!linux_apply_rebuild_curve_targets(context)) return false;",
                 "the Linux curve phase rebuilds targets after an NVML offset clear")
    require_text(_p(ctx, "linux_backend_apply_context.h"),
                 "if (!linux_curve_rebuild_keeps_shape(planned, rebuilt)) {",
                 "a Linux curve rebuild that changed the plan's shape is refused, not written")
    require_text(_p(ctx, "linux_backend_apply_context.h"), "context->plannedBuild = rebuilt;",
                 "Linux exact offset metadata is refreshed with rebuilt targets")
    require_text(linux_mutation_cpp, "if (context->plannedBuild.failed || context->plannedBuild.deferred)",
                 "unresolved exact targets cannot reach the Linux VF writer")
    require_text(linux_mutation_cpp, "authoringReplay && !context->ceiling->armed",
                 "Linux authoring without an installed ceiling chooses a single batch")
    require_text(_p(ctx, "linux_backend_vf_write.h"), "if (policy == VF_WRITE_SINGLE_BATCH) maxBatchPasses = 1;",
                 "the Linux writer enforces the selected batch limit")
    require_order_in_operation(linux_mutation_cpp, "case LINUX_MUTATION_CURVE:",
                 "if (context->plannedBuild.failed || context->plannedBuild.deferred)",
                 "bool curveOk = apply_curve_offsets_verified(",
                 "Linux rejects deferred compilation before submitting a VF write")
    require_text(linux_mutation_cpp,
                 "exactMask[i] = built.pointExactOffset[i] || built.pointCapturedIntent[i];",
                 "Linux submits exact compiled offsets as well as captured controls")
    require_text(linux_mutation_cpp, "context.plannedBuild = curveBuild;",
                 "the Linux rebuild is compared with the build the phase plan used")
    require_text(_p(ctx, "linux_curve_targets.h"),
                 "linux_curve_rebuild_first_changed_point(planned, rebuilt) < 0;",
                 "equal Linux target counts cannot hide a changed point mask or voltage topology")
    require_text(apply_cpp, "long long anchorKHz = curve_point_stored_lock_anchor_khz(",
                 "an interactive stored-lock anchor uses the provenance-aware anchor rule")
    # ...and writing must not re-derive them from the live base, which is the
    # very sample that moved.
    forbid_text(targets_h, "offset = (long long)desired->curvePointMHz[ci] * 1000 - base;",
                "projected points keep the requested offset, not absolute-minus-live-base")
    require_text(_p(ctx, "linux_curve_targets.h"),
                 "desired_curve_point_kind(desired, i) == DESIRED_CURVE_ABSOLUTE",
                 "Linux target building honours the same provenance rule")
    forbid_text(targets_h, "desired->curvePointFromGpuOffset[ci] && gpuPolicyViaCurveBatch",
                "offset ownership is routing-independent: a profile with no GPU offset never sets that flag")

    # One answer to "what offset does this point want?", shared by the initial
    # build, the correction loop and Linux.  Four private copies is what made
    # each earlier fix cover only part of the system: the correction loop kept
    # deriving `absolute - live base` after the build site stopped, so a tail
    # miss under load sent it in to overwrite already-correct points.
    policy_h = _p(ctx, "curve_point_offset_policy.h")
    require_text(policy_h, "static inline long long curve_point_target_offset_khz(",
                 "the shared curve-point offset policy exists")
    require_text(targets_h, "desired_curve_point_offset_khz(desired,",
                 "the initial target build asks the shared offset policy")
    require_text(_p(ctx, "linux_curve_targets.h"), "desired_curve_point_offset_hz(desired,",
                 "the Linux target build asks the exact shared offset policy")
    require_text(_p(ctx, "desired_curve_intent.h"), "desired_curve_point_offset_khz(d, ci,",
                 "exact point conversion preserves the legacy shared offset policy")
    require_text(_p(ctx, "desired_curve_intent.h"), "curve_point_target_offset_khz(&request)",
                 "the tagged runtime adapter preserves the legacy shared offset policy")
    require_text(correction_policy_h, "curve_point_target_offset_khz(&want)",
                 "the correction loop preserves the shared offset policy")
    forbid_text(apply_cpp, "long long targetKHz = (long long)raw_curve_khz_from_display_mhz(targetMHz);",
                "the correction loop may not re-derive a point's offset from the live base itself")

    # A point landing far below the requested curve is how a wrong result hides
    # behind severity=success: slot 1 reported a clean apply with points 74/75
    # sitting 465 and 360 MHz low. The count has to be in the log unconditionally.
    require_text(_p(ctx, "gpu_backend_apply_diagnostics.h"), "post-apply SHORTFALL:",
                 "an apply that lands far below the requested curve says so")
    require_text(_p(ctx, "gpu_backend_apply_diagnostics.h"), "refusedPlaceholder",
                 "the shortfall line excludes the driver-refused placeholder, so it is not permanently on")
    # The GUI Apply path is the one the first fix missed: a profile load sets the
    # flag, but clicking Apply rebuilds the request from the editor, whose VF
    # fields show the same projection and carry the same stale absolutes.
    require_text(_p(ctx, "main_runtime_control.cpp"), "desired->curvePointFromGpuOffset[ci] = gc_bool8_from_bool(",
                 "the GUI capture records curve-point provenance too")
    require_text(_p(ctx, "app_shared.h"), "static inline void gui_set_curve_point_origin(",
                 "editor ownership and provenance are recorded through one setter")
    forbid_text(_p(ctx, "ui_main.cpp"), "g_app.guiCurvePointExplicit[ci] = true;",
                "no site may claim editor ownership without stating provenance")
    # Provenance describes the VALUE it travels with, so every path that copies,
    # merges, clears or synthesizes a curve point has to carry it too.  The
    # active service intent and the profile/CLI merges are exactly the paths an
    # under-load automatic replay uses; a dropped flag silently turns a
    # projected point back into a typed absolute, which is the original defect.
    require_text(_p(ctx, "config_profiles_ui.cpp"),
                 "base->curvePointFromGpuOffset[i] = override->curvePointFromGpuOffset[i];",
                 "the Windows settings merge carries per-point provenance")
    require_text(_p(ctx, "linux_port_profiles.cpp"),
                 "base->curvePointFromGpuOffset[i] = incoming->curvePointFromGpuOffset[i];",
                 "the Linux settings merge carries per-point provenance")
    require_text(_p(ctx, "service_desired_mutation_policy.h"),
                 "merged.curvePointFromGpuOffset[i] = requested->curvePointFromGpuOffset[i];",
                 "durable service intent keeps per-point provenance across sparse merges")
    require_text(_p(ctx, "service_desired_mutation_policy.h"),
                 "desired->curvePointFromGpuOffset[i] = 0;",
                 "projecting a request to available domains clears dropped point provenance")
    require_text(_p(ctx, "desired_settings_ui_policy.h"),
                 "left->curvePointFromGpuOffset[i] !=",
                 "struct equality treats provenance as state, not metadata")
    require_text(_p(ctx, "linux_tui_actions.cpp"),
                 "desired.curvePointFromGpuOffset[index] = 0;",
                 "a Linux TUI hand edit makes that point an absolute target")
    forbid_text(_p(ctx, "ui_main.cpp"),
                "g_app.guiCurvePointExplicit[g_app.lockedCi] = true;",
                "the lock anchor edit goes through the ownership+provenance setter")

    # The correction loop must terminate on its own evidence. Its per-point
    # `stuck` bookkeeping is reachable only for locked tail points, so a non-tail
    # point the driver would not move was reclassified every pass and never ended
    # the loop: 25 passes at ~1 s each, all holding the hardware gate.
    # Since 2026-09-24 those decisions are pure (apply_correction_policy.h) and
    # executed by tests/apply_correction_tests.cpp; these gates pin the wiring.
    correction_h = _p(ctx, "apply_correction_policy.h")
    require_text(correction_h,
                 "s.fixedPoint = correctionPass > 0 && s.unconverged > 0 && s.improved == 0;",
                 "correction loop detects a pass in which no point improved")
    require_text(apply_cpp, "ApplyCorrectionLoopOutcome loop = apply_run_correction_loop(",
                 "the apply runs the tested correction loop, not an inline copy")
    require_text(correction_h, "offsetsOut[ci] = floorKHz;",
                 "uniform tail floor offset exists for correction passes")
    require_text(correction_h, "const int floorKHz = vf_offset_range_flatten_floor_khz(range);",
                 "the correction tail floor comes from the shared range policy")
    require_text(correction_h, "want.liveBaseKHz = apply_correction_live_base_khz(rb, ci);",
                 "a correction offset is absolute over the live base, never cumulative")
    require_text(apply_cpp, "return st.fixedPoint;",
                 "the fixed-point verdict actually reaches the loop driver")
    require_text(apply_cpp, "curveRequestOk = loop.verified;",
                 "only a verified correction pass makes the curve request succeed")
    # ...but it must not leave before the pass has been VERIFIED. The
    # convergence bookkeeping counts a point unconverged on exact equality,
    # while the apply is verified against curve_point_verify_tolerance_mhz(), so
    # a pass can land the whole curve inside tolerance, report
    # `unconverged>0 improved=0`, and reach a fixed point that IS the requested
    # result. Breaking first left curveRequestOk false and rolled back a curve
    # that had verified.
    require_order_in_operation(
        correction_h,
        "static ApplyCorrectionLoopOutcome apply_run_correction_loop(int maxPasses,",
        "if (verify(pass)) {",
        "if (fixedPoint) {",
        "a correction pass is verified before the fixed-point exit, so a curve "
        "within tolerance is not failed for missing exact equality")

    # A clamp the GPU has never had is not a clamp that was declined. Refusing
    # on both broke every profile switch away from an undervolt on families
    # whose driver answers NOT_SUPPORTED to nvmlDeviceSetGpuLockedClocks (the
    # API is Volta and newer; Pascal is a fully supported family here).
    require_text(ceiling_policy_h, "APPLY_CEILING_ARM_UNSUPPORTED,",
                 "an absent locked-clock control is a distinct arm result")
    require_text(ceiling_policy_h, "if (result == APPLY_CEILING_ARM_UNSUPPORTED &&",
                 "only an UNSUPPORTED clamp may let a transition through; a "
                 "REFUSED one still refuses")
    require_text(ceiling_policy_h, "reason == APPLY_CEILING_REASON_RESET_DROPS_CAP ||",
                 "an absent clamp may permit a lock-free transition")
    require_text(ceiling_policy_h, "reason == APPLY_CEILING_REASON_REQUESTED_FLATTEN))",
                 "a VF flatten remains usable without NVML hard-lock support")
    require_text(ceiling_policy_h, "static inline bool apply_clock_control_proven_absent(",
                 "reset and rollback use one conservative absent-control rule")
    require_text(_p(ctx, "gpu_backend_apply.cpp"),
                 "apply_clock_control_proven_absent(",
                 "Windows skips an inapplicable Pascal reset only without a retained pin")
    require_text(rollback_h, "apply_clock_control_proven_absent(",
                 "Windows recovery recognizes an absent Pascal lock domain after stock verifies")
    require_text(_p(ctx, "main_service_apply_runtime.cpp"),
                 "apply_clock_control_proven_absent(",
                 "explicit Windows Reset recognizes an absent Pascal lock domain")
    require_text(linux_ceiling_h, "linux_clock_control_proven_absent(g, t)",
                 "Linux baseline and final lock use the absent-control rule")
    require_text(linux_rollback_h, "const bool noClockControl = linux_clock_control_proven_absent(g, t);",
                 "Pascal rollback restores prior settings when no cap can exist")
    require_text(_p(ctx, "linux_backend_reset.h"), "bool noControl = linux_clock_control_proven_absent(g, *context->ceiling);",
                 "explicit Linux Reset skips an absent locked-clock domain")
    require_text(ceiling_policy_h,
                 "static inline bool apply_clock_ceiling_proceeds_unprotected(",
                 "the log line for an unprotected transition shares the rule "
                 "that permits it")
    require_text(guard_h, "log_unprotected_if_proceeding();",
                 "the Windows guard says so out loud when it proceeds without "
                 "the clamp it wanted")
    require_text(linux_ceiling_h, "PROCEEDING UNPROTECTED",
                 "the Linux arming phase says so out loud too")
    # Both of those lines must diagnose the ATTEMPT, not the GPU. A lock-less
    # request may only use the open-ended clamp form -- the symmetric one would
    # add a clock floor nobody asked for -- so NOT_SUPPORTED there is also what
    # a driver with working locked-clock control returns when it rejects a 0
    # minimum. "This GPU has no locked-clock control" would be a wrong diagnosis
    # in that case and would send the reader hunting the wrong fault. The
    # stronger claim stays legal in refusal_message(), which is only reachable
    # when the request names its own lock and BOTH forms were therefore tried.
    for shard in (guard_h, linux_ceiling_h):
        require_text(shard, "every clamp form this request may use",
                     "an unprotected-transition log line states what was "
                     "actually established -- no permitted form was supported "
                     "-- rather than diagnosing the GPU")
    require_text(_p(ctx, "main_runtime_nvml.cpp"),
                 "*notSupportedOut = (r == NVML_ERROR_NOT_SUPPORTED);",
                 "the Windows clamp write reports NOT_SUPPORTED distinctly from "
                 "any other refusal")

    # And the wedge watchdog must not read a queued fan pulse's age as a driver
    # hang. The pulse stamps its heartbeat BEFORE queuing on the runtime lock, so
    # waiting behind a slow apply looked identical to hanging inside nvml.dll;
    # the service killed a working driver, broke the client's apply and locked
    # out automatic restore. A wedge stops every stamp, so progress is the signal.
    require_text(_p(ctx, "main_service_host_passes.h"), "progressAgeMs > SERVICE_FAN_PULSE_WEDGE_TIMEOUT_MS",
                 "the wedge verdict also requires the hardware gate to have stopped moving")
    require_text(diagnostics_cpp, "service_note_hardware_progress();",
                 "an apply advancing a phase stamps gate progress, so slow is not read as wedged")
    require_order_in_operation(
        _p(ctx, "clock_reset_policy.h"),
        "static ApplyRecoveryResult reset_core_clock_controls(",
        "result.gpuOffset.verified = resetScalar();",
        "result.curve.verified = resetCurve();",
        "independent scalar reset verifies before the curve reset")
    require_order_in_operation(
        _p(ctx, "clock_reset_policy.h"), "static ApplyRecoveryResult reset_core_clock_controls(",
        "result.curve.verified = resetCurve();", "result.curve.verified && verifyScalar();",
        "named controls are verified again after the final VF reset")

    # --- 2026-09-23 audit follow-up -------------------------------------------
    # The apply's correction phase is bounded by the budget its client deadline
    # is derived from. Losing either call leaves applies that silently outrun
    # the client and report "outcome unknown" for a write that landed.
    budget_h = _p(ctx, "apply_correction_budget_policy.h")
    require_text(budget_h, "static inline bool apply_correction_pass_may_start(",
                 "the correction-pass budget rule is one named policy")
    require_text(budget_h, "SERVICE_APPLY_HANDLER_BUDGET_MS -",
                 "the correction budget is derived from the handler budget")
    require_text(apply_cpp, "if (apply_correction_pass_may_start(correctionPass,",
                 "every correction pass asks the budget before it writes")
    for needle in ("hasLock ? 3 : 2,\n                correctionDeadlineTickMs);",
                   "correctedCurveMask, hasLock ? 3 : 2, correctionDeadlineTickMs);"):
        require_text(apply_cpp, needle,
                     "the apply's curve batch and correction passes carry the "
                     "per-point fallback deadline")
    require_text(_p(ctx, "gpu_backend_curve_write.h"),
                 "if (!apply_fallback_write_may_start(GetTickCount64(), fallbackDeadlineTickMs)) {",
                 "the ~1 s per-point fallback writes honour the apply deadline")

    # Linux must accept the same driver-pinned placeholder VF entry as Windows,
    # or a selective offset spends its whole pass budget and rolls back.
    require_text(_p(ctx, "linux_backend_vf_write.h"),
                 "vf_offset_zero_readback_is_benign(desiredOffsets[i],",
                 "the Linux VF writer shares the placeholder-refusal rule")
    for writer in ("linux_backend_vf_write.h", "gpu_backend_curve_write.h"):
        require_text(_p(ctx, writer), "if (benignZero[i] && refusalProven) {",
                     "a zero readback counts as a refusal only when the write is known to have landed")

    # A Reset that could not even attempt the locked-clock release must not
    # report "Reset applied." while a pin or retained clamp may be active.
    require_text(_p(ctx, "main_service_apply_runtime.cpp"),
                 "The clock lock could not be released because NVML is not ready",
                 "an unattempted lock release is a failed Reset when a lock may exist")
    # A successful Reset drops the lock markers before the post-reset refresh
    # and snapshot (service_reset_lock_policy.h): live detection never clears
    # markers it does not own, so a Reset that left them made every later
    # snapshot report the old lock over a stock driver.
    reset_runtime_cpp = _p(ctx, "main_service_apply_runtime.cpp")
    require_order_in_operation(
        reset_runtime_cpp, "static bool service_reset_all(",
        "g_serviceHasActiveDesired = false;",
        "if (releaseLockMarkers) service_clear_lock_markers(&g_app);",
        "Reset clears the lock markers together with the dropped intent")
    require_order_in_operation(
        reset_runtime_cpp, "static bool service_reset_all(",
        "if (releaseLockMarkers) service_clear_lock_markers(&g_app);",
        "if (!refresh_global_state(detail, sizeof(detail))) {",
        "Reset clears the lock markers before the post-reset refresh and snapshot")
    require_text(reset_runtime_cpp,
                 "service_reset_releases_lock_markers(recovery);",
                 "only a verified, released lock domain clears the Reset's lock markers")
    require_text(_p(ctx, "main_state_sync.cpp"),
                 "service_snapshot_lock_projection(snapshotLockFromActiveDesired,",
                 "the service snapshot reports its lock through the tested projection")
    require_text(_p(ctx, "gpu_backend_apply.cpp"),
                 "service_clear_lock_markers(&g_app);",
                 "a no-lock Apply and a Reset clear the same lock markers")

    # The VEH recognises every NVAPI/NVML image, not one literal spelling.
    crash_cpp = _p(ctx, "main_crash_artifacts.cpp")
    require_text(crash_cpp, "return gc_crash_module_is_nvidia_control_library(modulePath);",
                 "the driver-crash VEH uses the shared module predicate")
    forbid_text(crash_cpp, 'wcsstr(modPath, L"nvapi64.dll")',
                "no literal nvapi64.dll match: it misses nvapi64_impl.dll and ARM64")

    # A power-only GUI Apply is sparse; the shape is one tested decision.
    require_text(_p(ctx, "main_runtime_capture.cpp"),
                 "GuiApplyShape shape = gui_apply_shape(changed);",
                 "the GUI apply shape comes from gui_apply_shape_policy.h")

    # --- Once-per-crash ownership handback (ownership_handback_policy.h) -----
    # Every rule here guards an ordering or a boundary whose loss is silent:
    # the service still starts, and only a crash in the right window shows it.
    handback_cpp = _p(ctx, "main_service_ownership_handback.cpp")
    apply_runtime_cpp = _p(ctx, "main_service_apply_runtime.cpp")
    named_graphics_h = _p(ctx, "gpu_backend_graphics_offset.h")
    require_order_in_operation(
        _p(ctx, "linux_graphics_offset_control.h"), "static inline bool linux_write_named_graphics(",
        "!(state.prepared & bit)", "nvml_exact_clock_write(",
        "Linux named graphics writes require durable preparation before a setter")
    require_text(_p(ctx, "linux_daemon_record_store.h"), "graphics_scalar_operation_prepare(ctl.gpu.graphicsRecovery, record.graphicsControlSurfaces,",
                 "the Linux journal publishes named write permission only after a durable store")
    require_order_in_operation(
        _p(ctx, "linux_auto_restore_runtime.h"), "static LinuxAutoRestoreOutcome daemon_automatic_restore_write(",
        "!store_daemon_record(ctl, LINUX_DAEMON_RECORD_PREPARED", "linux_backend_apply(&ctl.gpu, ceiling, &request,",
        "automatic Linux replay prepares a durable recovery journal before hardware writes")
    require_text(_p(ctx, "linux_daemon_boot.h"),
                 'daemon_enter_uncertain_state(ctl, "saved named graphics controls were not restored")',
                 "an aborted startup replay retains pending named-control recovery")
    require_order_in_operation(
        _p(ctx, "linux_graphics_offset_control.h"), "static inline bool linux_finalize_named_graphics_reset(",
        "linux_verify_graphics_recovery_zero(g, false)", "!unlock()",
        "Linux verifies all named zero controls before clock protection can be released")
    require_order_in_operation(
        named_graphics_h, "static bool nvapi_write_named_gpu_offset(",
        "!nvapi_prepare_named_gpu_offset(surface)", "nvml_exact_clock_write(",
        "named graphics controls prepare durable recovery before submission")
    require_text(handback_cpp, "service_ownership_marker_decode(bytes, read, out)",
                 "ownership recovery decodes the frozen and current marker layouts")
    require_text(handback_cpp, "marker.graphicsControlSurfaces = g_app.gpuOffsetRecoverySurfaces;",
                 "a new pre-write marker retains adopted named-control coverage")
    require_order_in_operation(
        handback_cpp, "static bool service_ownership_marker_ensure_before_write(",
        "!service_ownership_marker_store(&marker)",
        "if (namedResetTakeover) service_ownership_handback_finish_locked();",
        "explicit Reset persists adopted named controls before retiring pending authority")
    require_order_in_operation(
        apply_runtime_cpp, "static bool service_reset_all(",
        "!service_ownership_handback_superseded_by_reset_locked()",
        "!service_invalidate_oc_apply_proof_before_write()",
        "a mismatched pending graphics target refuses Reset before its write boundary")
    require_order_in_operation(
        handback_cpp, "static bool service_ownership_handback_run_locked(",
        "service_selected_gpu_write_epoch_is_current(gpuEpoch)",
        "g_app.gpuOffsetRecoverySurfaces |= g_serviceHandbackMarker.graphicsControlSurfaces;",
        "named recovery evidence binds to the selected GPU before adoption")
    require_order_in_operation(
        handback_cpp, "static bool service_ownership_handback_run_locked(",
        "g_app.gpuOffsetRecoverySurfaces |= g_serviceHandbackMarker.graphicsControlSurfaces;",
        "resetOk = service_reset_all(",
        "handback restores named recovery evidence before resetting controls")
    require_text(apply_cpp, "!service_ownership_marker_ensure_before_write()) {",
                 "the apply records GPU ownership at its pre-write boundary")
    require_text(apply_runtime_cpp, "!service_ownership_marker_ensure_before_write(true)) {",
                 "Reset records GPU ownership at its pre-write boundary")
    require_text(apply_runtime_cpp,
                 'service_ownership_marker_clear("reset to stock succeeded");',
                 "only a successful reset to stock retires the ownership marker")
    require_order_in_operation(
        apply_runtime_cpp,
        "static bool service_apply_desired_settings(const DesiredSettings* desired",
        "service_ownership_handback_before_write_locked(",
        "service_release_dropped_points(",
        "leftover points are looked up after a pending handback, on the GPU as it is then")
    require_order_in_operation(
        apply_runtime_cpp,
        "static bool service_apply_desired_settings(const DesiredSettings* desired",
        "service_ownership_handback_before_write_locked(",
        "apply_desired_settings_service(hardwareRequest, interactive,",
        "a pending handback runs before any apply is layered over it")
    require_order_in_operation(
        handback_cpp,
        "static bool service_ownership_handback_run_locked(",
        "inFlight.handbackAttempts = g_serviceHandbackMarker.handbackAttempts + 1u;",
        "fanOk = nvml_emergency_fan_handback(",
        "the handback counts its attempt before its first write (loop guard)")
    require_order_in_operation(
        handback_cpp,
        "static bool service_ownership_handback_run_locked(",
        'ServiceHardwareWorkScope hardwareWork("ownership handback");',
        "fanOk = nvml_emergency_fan_handback(",
        "the handback runs inside a watched hardware-work scope")
    for shard in ("main_service_apply_runtime.cpp",):
        require_text(_p(ctx, shard), "ServiceHardwareWorkScope hardwareWork(",
                     "apply and Reset run inside watched hardware-work scopes")
    require_text(_p(ctx, "main_service_host_passes.h"), "service_hardware_work_is_wedged(",
                 "the wedge watchdog watches every hardware-work scope, not only "
                 "a queued fan pulse")
    require_order_in_operation(
        handback_cpp,
        "static bool service_ownership_handback_run_locked(",
        "fanOk = nvml_emergency_fan_handback(",
        "resetOk = service_reset_all(",
        "the fan, the only state unsafe without a controller, is returned first")
    require_text(service_host_cpp, "service_ownership_handback_prepare_at_startup(",
                 "service startup decides the ownership handback before RUNNING")
    require_order_in_operation(
        _p(ctx, "main_service_logon_coordinator.cpp"),
        "static void service_lifecycle_process_wake(",
        "service_lifecycle_attempt_ownership_handback();",
        "service_lifecycle_attempt_logon();",
        "no automatic write is layered over a crashed instance's owned state")
    linux_daemon_cpp = _p(ctx, "linux_daemon.cpp")
    require_order_in_operation(
        linux_daemon_cpp, "static void daemon_load_state_at_start(LinuxGpuController& ctl)",
        "daemon_fan_ownership_handback_at_start(ctl);",
        "load_startup_policy_at_boot(ctl);",
        "the Linux fan handback runs before any startup write")
    require_order_in_operation(
        linux_daemon_cpp, "static void daemon_load_state_at_start(LinuxGpuController& ctl)",
        "load_auto_restore_guard_at_boot(ctl);",
        "daemon_fan_ownership_handback_at_start(ctl);",
        "the guard is loaded before a handback give-up latches it")
    require_order_in_operation(
        linux_daemon_cpp, "static int daemon_run_owned(const char* configPath)",
        "daemon_load_state_at_start(ctl);",
        "pl_thread_start(&fanThread, fan_reassert_thread",
        "the Linux fan handback runs before the fan worker exists")
    require_text(linux_daemon_cpp,
                 "!daemon_fan_ownership_ensure_before_write(ctl, &committedDesired,",
                 "an explicit Linux apply records fan ownership before writing")
    require_order_in_operation(
        _p(ctx, "linux_auto_restore_runtime.h"),
        "static LinuxAutoRestoreOutcome daemon_automatic_restore_write(",
        "daemon_fan_ownership_ensure_before_write(ctl, &committed,",
        "LinuxMutationResult mutation = linux_backend_apply(",
        "an unattended Linux write records fan ownership before writing")
    require_order_in_operation(
        _p(ctx, "linux_fan_ownership.h"),
        "// Return an inherited manual fan on its recorded adapter.",
        "inFlight.handbackAttempts = marker.handbackAttempts + 1u;",
        "bool autoOk = daemon_fan_ownership_return_or_cool(ctl, &report);",
        "the Linux handback records itself in flight before writing (loop guard)")
    require_order_in_operation(
        _p(ctx, "linux_fan_ownership.h"),
        "static void daemon_fan_ownership_handback_at_start(LinuxGpuController& ctl)",
        "ctl.fanOwnershipHandbackDeferred = true;",
        "daemon_fan_ownership_run_handback(ctl, marker);",
        "startup defers or runs the counted handback, never an uncounted write")
    # A clean Windows stop returns every write this process made whose return
    # was never proven, so the next start never runs a crash handback for it.
    require_order_in_operation(
        _p(ctx, "main_service_host_passes.h"),
        "static bool service_main_reset_for_stop(",
        "ownership_graceful_stop_reset(",
        "bool resetOk = service_reset_all(",
        "the graceful-stop reset covers unreturned writes, not only owned intent")
    # A VF batch refused for out-of-range offsets is counted once.  The
    # preserve-across-memory branch used to count the same refusal again.
    require_text(apply_cpp,
                 "!curveRequest && !curveBatchOk &&\n            curveRequestOk)",
                 "the curve-preserve failure is not counted twice after a refused batch")
    # A proven curve-plan refusal (a lock below a pre-tail point, an anchor or
    # tail beyond the range, a floor point) happens before the clamp is armed
    # or the reset-to-stock runs.  It used to be refused only after both, with
    # a bare `return false` that left the GPU on the stock curve under the clamp.
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired,",
        "if (!apply_curve_plan_precheck_before_writes(desired, result, resultSize)) {",
        "ApplyClockCeilingGuard clockCeiling(desired, releasesCurveCeiling,",
        "the curve-plan refusal runs before the first clock write")
    require_order_in_operation(
        apply_cpp,
        "static bool apply_desired_settings_service(const DesiredSettings* desired,",
        "if (!apply_curve_plan_precheck_before_writes(desired, result, resultSize)) {",
        "if (!reset_oc_before_gui_apply(desired, result, resultSize,",
        "the curve-plan refusal runs before reset-to-stock")
    require_text(apply_cpp,
                 "return apply_recover_clock_failure(clockCeiling, refusal, result, resultSize);",
                 "a post-reset pre-tail refusal recovers instead of returning bare")
    # The apply measures every target from the post-reset readback; the reset
    # must fail rather than let it build on a pre-reset sample.
    forbid_text(reset_cpp, "read_live_curve_snapshot_settled(4, 25, nullptr);",
                "the post-reset curve readback result is not discarded")
    forbid_text(reset_cpp, "refresh_global_state(result, resultSize);",
                "the post-reset refresh does not write into the caller's result")
    # Per-point VF negative floor decoupling (Windows + Linux + capture):
    # scalar P0 graphics offset bounds stay strict, while VF per-point bounds
    # widen negative floors on boards that permit negative graphics offsets.
    require_text(_p(ctx, "vf_offset_range_runtime.h"), "vf_offset_range_for_vf_points(",
                 "Windows runtime derives VF per-point range from scalar graphics bounds")
    require_text(_p(ctx, "hardware_capture_getters.h"), "vf_offset_range_for_vf_points_hz(",
                 "passive capture derives VF per-point limits without truncating scalar bounds")
    require_text(_p(ctx, "linux_backend_nvml_write.cpp"), "vf_offset_range_for_vf_points(",
                 "Linux NVML range query derives VF per-point bounds from scalar graphics bounds")
    require_text(_p(ctx, "linux_backend_vf_write.h"), "vf_offset_range_for_vf_points(",
                 "Linux VF writer applies the shared VF per-point range rule")
    require_text(_p(ctx, "linux_graphics_offset_control.h"), "vf_offset_range_for_vf_points(",
                 "Linux modeled transition planner applies the shared VF per-point range rule")
    require_text(_p(ctx, "linux_memory_curve_policy.h"), "vf_offset_range_for_vf_points(",
                 "Linux memory-preserve precheck applies the shared VF per-point range rule")

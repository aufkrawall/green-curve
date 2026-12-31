# SPDX-FileCopyrightText: Copyright (c) 2026 aufkrawall
# SPDX-License-Identifier: MIT
"""Source gates for the headless GPU/OS simulation infrastructure.

One-way dependency (never imports build.py), invoked from
tools/security_gates.py so `python build.py --gates` and `--test` enforce
simulation roster completeness, safety oracle presence, fixture wiring, and
regression guards for bugs discovered by simulation.
"""
import os
import subprocess
import sys


def check_all(ctx, require_text, forbid_text):
    """Verify simulation profiles, oracles, fixtures, and bug-fix invariants."""
    tests_dir = os.path.join(ctx.SCRIPT_DIR, "tests")
    tools_dir = os.path.join(ctx.SCRIPT_DIR, "tools")

    # 1. GPU profile catalog must keep all generations + unsupported read+write.
    profiles_h = os.path.join(tests_dir, "sim_gpu_profiles.h")
    for fn in (
        "make_pascal_gp102_profile",
        "make_turing_tu102_profile",
        "make_ampere_ga102_profile",
        "make_lovelace_ad102_profile",
        "make_blackwell_gb205_profile",
        "make_unsupported_future_profile",
        "make_fanless_notebook_profile",
        "make_cmp_mining_profile",
        "make_integrated_soc_profile",
    ):
        require_text(profiles_h, fn, f"simulation GPU roster keeps {fn}")

    # 2. Universal safety oracles must remain defined.
    invariants_h = os.path.join(tests_dir, "sim_invariants.h")
    for oracle in (
        "oracle_check_thermal_safety",
        "oracle_check_no_orphaned_manual_fan",
        "oracle_check_fan_truthfulness",
        "oracle_check_no_overdrive",
        "oracle_check_lock_order",
        "oracle_check_gpu_untouched",
        "oracle_check_unsupported_gpu_rw",
        "oracle_check_curve_tracks_rising_temp",
    ):
        require_text(invariants_h, oracle, f"simulation invariant catalog keeps {oracle}")

    # 3. Integrated Linux/Windows headless simulators, differential tests, and
    #    the stateful_sim libFuzzer target must stay wired in build gates.
    security_gates_py = os.path.join(tools_dir, "security_gates.py")
    require_text(security_gates_py, '"linux_full_sim_fixture"',
                 "integrated Linux headless simulator stays wired in LINUX_FIXTURES")
    require_text(security_gates_py, "run_windows_full_sim_fixture(",
                 "integrated Windows headless simulator stays wired in --test")
    require_text(security_gates_py, '"stateful_sim": 10',
                 "stateful_sim libFuzzer target stays registered in FUZZ_TARGETS")

    reg_sources_py = os.path.join(tools_dir, "regression_sources.py")
    require_text(reg_sources_py, "'sim_virtual_world_tests.cpp'",
                 "virtual world self-tests stay wired in regression_sources.py")
    require_text(reg_sources_py, "'sim_differential_tests.cpp'",
                 "cross-platform differential sim tests stay wired in regression_sources.py")

    reg_main_cpp = os.path.join(tests_dir, "regression_main.cpp")
    require_text(reg_main_cpp, "run_sim_virtual_world_tests()",
                 "regression_main invokes virtual world self-tests")
    require_text(reg_main_cpp, "run_sim_differential_tests()",
                 "regression_main invokes cross-platform differential sim tests")

    # 4. Regression guard for the failed-Apply manual-fan handback bug found by
    #    the Windows service random-walk simulator: both write-failure retirement
    #    sites MUST call service_release_owned_fan_on_write_failure() BEFORE
    #    service_disable_automatic_restore().
    lifecycle_apply_cpp = os.path.join(ctx.SOURCE_DIR, "main_service_lifecycle_apply.cpp")
    require_text(lifecycle_apply_cpp, "static bool service_release_owned_fan_on_write_failure(",
                 "Windows service defines owned-fan release for failed writes")
    require_text(lifecycle_apply_cpp, 'ServiceHardwareWorkScope hardwareWork("failed-apply fan handback");',
                 "failed-apply fan handback runs under hardware wedge watchdog coverage")
    require_text(os.path.join(ctx.SOURCE_DIR, "fan_emergency_handback_policy.h"),
                 "fan_emergency_handback_execute(",
                 "shared non-transactional emergency fan handback policy exists")
    for rel_src in ("main_service_pipe_switch.cpp",
                    "main_service_lifecycle_apply.cpp"):
        src_path = os.path.join(ctx.SOURCE_DIR, rel_src)
        with open(src_path, "r", encoding="utf-8", errors="replace") as handle:
            text = handle.read()
        dis_pos = text.find("service_disable_automatic_restore(")
        call_region = text[:dis_pos] if dis_pos >= 0 else ""
        # Require an actual call (not just a function definition signature) before disable.
        has_call = False
        idx = 0
        while True:
            pos = call_region.find("service_release_owned_fan_on_write_failure(", idx)
            if pos < 0:
                break
            line_start = call_region.rfind("\n", 0, pos) + 1
            if "static bool " not in call_region[line_start:pos] and \
               "static void " not in call_region[line_start:pos]:
                has_call = True
                break
            idx = pos + 1
        if dis_pos < 0 or not has_call:
            print(f"Regression source check FAILED: {rel_src} must call "
                  f"service_release_owned_fan_on_write_failure() before "
                  f"service_disable_automatic_restore() so a failed Apply "
                  f"never strands a manual GPU fan")
            sys.exit(1)

    # 5. Exit-status normalization, mutex lifetime, lock-order wiring, fault
    #    scheduler, reference model, and shared emergency handback wiring.
    require_text(os.path.join(tests_dir, "test_exit_status.h"), "gc_test_exit_code(",
                 "centralized POSIX exit-code normalizer exists")
    for fx in ("regression_main.cpp", "linux_full_sim_fixture.cpp", "windows_full_sim_fixture.cpp"):
        require_text(os.path.join(tests_dir, fx), "gc_test_exit_code(",
                     f"{fx} normalizes failure exit statuses via gc_test_exit_code()")
    require_text(os.path.join(tests_dir, "linux_full_sim_harness.h"), "pl_mutex_destroy(&g_lock);",
                 "Linux simulator destroys g_lock cleanly across restarts")
    require_text(os.path.join(tests_dir, "windows_full_sim_win32_shim.h"), "check_disk_io(",
                 "Windows simulation shim wires LockOrderOracle::check_disk_io()")
    require_text(os.path.join(tests_dir, "linux_full_sim_harness.h"), "check_disk_io(",
                 "Linux simulation harness wires LockOrderOracle::check_disk_io()")
    require_text(os.path.join(tests_dir, "sim_fault_scheduler.h"), "SimFaultScheduler",
                 "deterministic transaction-level fault scheduler header exists")
    require_text(os.path.join(tests_dir, "sim_reference_model.h"), "ref_verify_successful_apply(",
                 "independent reference model header exists")
    require_text(os.path.join(tests_dir, "stateful_sim_fuzz.h"), "fan_emergency_handback_execute(",
                 "stateful fuzzer executes production emergency fan handback policy")
    require_text(os.path.join(tests_dir, "stateful_sim_fuzz.h"), "vf_tail_floor_measure(",
                 "stateful fuzzer exercises real tail-floor learning")
    for win_src in ("main_runtime_nvml_fans.cpp", "main_service_lifecycle_apply.cpp",
                    "main_fan_runtime_failure.cpp", "main_service_ownership_handback.cpp",
                    "main_service_reset_fan.h", "main_gpu_rollback.h"):
        require_text(os.path.join(ctx.SOURCE_DIR, win_src), "nvml_emergency_fan_handback(",
                     f"{win_src} uses non-transactional nvml_emergency_fan_handback()")
    for lnx_src in ("linux_fan_ownership.h", "linux_fan_runtime.h", "linux_daemon_serve.h"):
        require_text(os.path.join(ctx.SOURCE_DIR, lnx_src), "daemon_fan_ownership_return_or_cool(ctl, &report)",
                     f"{lnx_src} hands the fan back through daemon_fan_ownership_return_or_cool()")
    require_text(security_gates_py, '"integrated_sim_fuzz"',
                 "integrated production-path fuzz replay stays wired in LINUX_FIXTURES")
    require_text(security_gates_py, '"linux_tui_session_sim_fixture"',
                 "persistent Linux TUI session simulator stays wired in LINUX_FIXTURES")
    require_text(security_gates_py, "integrated_sim_fuzz.cpp",
                 "integrated production-path fuzz replay stays wired in Windows --test")
    require_text(security_gates_py, "windows_gui_sim.run_fixture(",
                 "Windows GUI session simulation stays wired in Windows --test")
    # The session simulations have to run the clients, not a copy of their rules.
    tests = os.path.join(ctx.SCRIPT_DIR, "tests")
    require_text(os.path.join(tests, "windows_gui_client_process.cpp"), '#include "main.cpp"',
                 "the GUI session simulation runs the production window")
    require_text(security_gates_py, '"linux_tui_actions.cpp"',
                 "the TUI session simulation links the production editor")
    import windows_gui_sim
    from sim_client_mutations import part_index
    names = part_index(os.path.join(tests, "windows_gui_session_scenarios.h"))
    if len(names) != windows_gui_sim.part_count(tests):
        print("Regression source check FAILED: kPartCount does not match the GUI session parts")
        sys.exit(1)
    require_text(os.path.join(tools_dir, "sim_mutation_check.py"), "MUTATIONS",
                 "simulation mutation testing runner exists")

    # A Windows mutation that no scheduled shard names would never run in CI.
    import re
    from sim_mutation_check import MUTATIONS
    workflow = os.path.join(ctx.SCRIPT_DIR, ".github", "workflows", "sim-extended.yml")
    with open(workflow, encoding="utf-8") as handle:
        named = {name for shard in re.findall(r'only: "([^"]+)"', handle.read()) for name in shard.split(",")}
    missing = [m["id"] for m in MUTATIONS if (m["suite"].startswith("win") or m["suite"] == "exit_test") and m["id"].split("_")[0] not in named]
    if missing:
        print(f"Regression source check FAILED: no CI shard runs {', '.join(missing)}")
        sys.exit(1)

    # 6. Execute negative-control self-tests for comparator & mutation classifier.
    for script in ("sim_differential_compare.py", "sim_mutation_check.py"):
        r = subprocess.run([sys.executable, os.path.join(tools_dir, script), "--self-test"],
                           cwd=ctx.SCRIPT_DIR, capture_output=True, text=True, timeout=60)
        if r.returncode != 0:
            print(f"Simulation tool self-test FAILED ({script}):\n{r.stdout}{r.stderr}")
            sys.exit(1)

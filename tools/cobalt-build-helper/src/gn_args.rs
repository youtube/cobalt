use std::fs;
use std::path::Path;
use std::process::Command;

fn set_override(overrides: &mut Vec<(&'static str, &'static str)>, key: &'static str, val: &'static str) {
    if let Some((_, existing)) = overrides.iter_mut().find(|(k, _)| *k == key) {
        *existing = val;
    } else {
        overrides.push((key, val));
    }
}

pub fn build_overrides(
    platform: &str,
    build_type: &str,
    fast_build: bool,
    lean_build: bool,
    optimize_for_size: bool,
    mem_gb: u64,
) -> Vec<(&'static str, &'static str)> {
    let mut overrides = Vec::new();
    set_override(
        &mut overrides,
        "v8_enable_webassembly",
        if lean_build { "false" } else { "true" },
    );
    set_override(&mut overrides, "cc_wrapper", "\"ccache\"");

    // Fast build: minimize compile/link time and RAM while keeping runtime features intact.
    if fast_build {
        for (k, v) in [
            ("symbol_level", "0"),
            ("blink_symbol_level", "0"),
            ("v8_symbol_level", "0"),
            ("use_debug_fission", "false"),
            ("strip_debug_info", "true"),
            ("enable_resource_allowlist_generation", "false"),
            ("is_component_build", "false"),
            ("use_thin_lto", "false"),
            ("is_cfi", "false"),
            ("treat_warnings_as_errors", "false"),
            ("fatal_linker_warnings", "false"),
            ("android_static_analysis", "\"off\""),
            ("use_ml_inliner", "false"),
            ("concurrent_links", "1"),
        ] {
            set_override(&mut overrides, k, v);
        }
    }

    // 32-bit ARM guard: avoid linker OOM on runners with < 24 GB RAM even when fast_build=false.
    if platform == "android-arm" && mem_gb < 24 {
        set_override(&mut overrides, "concurrent_links", "1");
    }

    // Lean build: disable unused runtime subsystems while preserving i18n & media codecs.
    if lean_build && build_type != "devel" {
        set_override(&mut overrides, "enable_nacl", "false");
        set_override(&mut overrides, "v8_enable_debugging_features", "false");
    }

    // Size optimization: smaller APK/native .so (pair with fast_build=false to keep ThinLTO).
    if optimize_for_size {
        for (k, v) in [
            ("optimize_for_size", "true"),
            ("symbol_level", "0"),
            ("blink_symbol_level", "0"),
            ("v8_symbol_level", "0"),
            ("use_debug_fission", "false"),
            ("strip_debug_info", "true"),
            ("enable_resource_allowlist_generation", "false"),
            ("exclude_unwind_tables", "true"),
            ("enable_profiling", "false"),
            ("v8_enable_debugging_features", "false"),
        ] {
            set_override(&mut overrides, k, v);
        }
    }

    overrides
}

pub fn merge_args(base: &str, overrides: &[(&str, &str)]) -> String {
    let mut updated = Vec::new();
    let mut seen: Vec<&str> = Vec::new();

    for line in base.lines() {
        let stripped = line.trim();
        let key = if !stripped.starts_with('#') {
            stripped.split_once('=').map(|(k, _)| k.trim())
        } else {
            None
        };

        if let Some(k) = key {
            if let Some((ok, ov)) = overrides.iter().find(|(ok, _)| *ok == k) {
                if !seen.contains(ok) {
                    updated.push(format!("{ok} = {ov}"));
                    seen.push(ok);
                }
                continue;
            }
        }
        updated.push(line.to_string());
    }

    for (k, v) in overrides {
        if !seen.contains(k) {
            updated.push(format!("{k} = {v}"));
        }
    }

    let mut result = updated.join("\n");
    result.push('\n');
    result
}

pub fn run_cli(args: &[String]) -> Result<(), String> {
    if args.len() != 7 {
        return Err(
            "Usage: gn-args <out_dir> <platform> <build_type> <fast_build> <lean_build> <optimize_for_size> <mem_gb>"
                .to_string(),
        );
    }

    let out_dir = Path::new(&args[0]);
    let platform = &args[1];
    let build_type = &args[2];
    let fast_build = args[3] == "true";
    let lean_build = args[4] == "true";
    let optimize_for_size = args[5] == "true";
    let mem_gb: u64 = args[6]
        .parse()
        .map_err(|e| format!("Invalid mem_gb '{}': {e}", args[6]))?;

    let tmp_args = out_dir.join("args.gn.new");
    let dst_args = out_dir.join("args.gn");
    let config_args = format!("cobalt/build/configs/{platform}/args.gn");

    // Delegate base args generation to upstream Cobalt's own cobalt/build/gn.py.
    let status = Command::new("python3")
        .args([
            "-c",
            "import sys; sys.path.insert(0, 'cobalt/build'); from gn import write_build_args; write_build_args(sys.argv[1], sys.argv[2], sys.argv[3], use_rbe=False, use_coverage=False, use_sccache=False)",
        ])
        .arg(&tmp_args)
        .arg(&config_args)
        .arg(build_type)
        .status()
        .map_err(|e| format!("Failed to invoke cobalt/build/gn.py: {e}"))?;

    if !status.success() {
        return Err(format!("cobalt/build/gn.py failed with status {status}"));
    }

    let base = fs::read_to_string(&tmp_args)
        .map_err(|e| format!("Failed to read {}: {e}", tmp_args.display()))?;
    let _ = fs::remove_file(&tmp_args);

    let overrides = build_overrides(
        platform,
        build_type,
        fast_build,
        lean_build,
        optimize_for_size,
        mem_gb,
    );
    let desired = merge_args(&base, &overrides);

    println!("====> Effective GN overrides:");
    for (k, v) in &overrides {
        println!("  {k} = {v}");
    }

    let needs_write = match fs::read_to_string(&dst_args) {
        Ok(existing) => existing != desired,
        Err(_) => true,
    };

    if needs_write {
        fs::write(&dst_args, desired)
            .map_err(|e| format!("Failed to write {}: {e}", dst_args.display()))?;
        fs::write(out_dir.join(".needs_gn_gen"), "")
            .map_err(|e| format!("Failed to touch .needs_gn_gen: {e}"))?;
    }

    Ok(())
}

pub fn compute_build_plan(
    mem_gb: u64,
    nproc: u64,
    fast_build: bool,
    timeout_minutes: u64,
) -> (u64, u64) {
    let max_by_mem = (mem_gb / 2).max(2);
    let jobs = if fast_build {
        nproc.min(max_by_mem)
    } else {
        let cap = if mem_gb >= 14 { 4 } else { 3 };
        nproc.min(cap)
    }
    .max(1);

    let ninja_timeout_m = timeout_minutes.saturating_sub(30).max(30);
    (jobs, ninja_timeout_m)
}

pub fn run_build_plan_cli(args: &[String]) -> Result<(), String> {
    if args.len() != 4 {
        return Err("Usage: build-plan <mem_gb> <nproc> <fast_build> <timeout_minutes>".to_string());
    }
    let mem_gb: u64 = args[0]
        .parse()
        .map_err(|e| format!("Invalid mem_gb '{}': {e}", args[0]))?;
    let nproc: u64 = args[1]
        .parse()
        .map_err(|e| format!("Invalid nproc '{}': {e}", args[1]))?;
    let fast_build = args[2] == "true";
    let timeout_minutes: u64 = args[3]
        .parse()
        .map_err(|e| format!("Invalid timeout_minutes '{}': {e}", args[3]))?;

    let (jobs, ninja_timeout_m) = compute_build_plan(mem_gb, nproc, fast_build, timeout_minutes);
    println!("JOBS={jobs}");
    println!("NINJA_TIMEOUT_M={ninja_timeout_m}");
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn merges_and_deduplicates_overrides_preserving_order() {
        let base = "# comment\nsymbol_level = 2\nfoo = true\nsymbol_level = 1\n";
        let overrides = vec![("symbol_level", "0"), ("cc_wrapper", "\"ccache\"")];
        let merged = merge_args(base, &overrides);
        assert_eq!(
            merged,
            "# comment\nsymbol_level = 0\nfoo = true\ncc_wrapper = \"ccache\"\n"
        );
    }

    #[test]
    fn arm_guard_sets_single_link_on_low_mem() {
        let ov = build_overrides("android-arm", "qa", false, false, false, 16);
        assert!(ov.contains(&("concurrent_links", "1")));
    }

    #[test]
    fn build_plan_respects_caps_and_min_timeout() {
        assert_eq!(compute_build_plan(7, 4, true, 360), (3, 330));
        assert_eq!(compute_build_plan(16, 8, false, 45), (4, 30));
        assert_eq!(compute_build_plan(8, 8, false, 20), (3, 30));
    }
}

use crate::retry::run_with_retry;
use std::env;
use std::time::{SystemTime, UNIX_EPOCH};

const MAX_ITERATIONS: u32 = 5;

fn build_gh_args(
    repo: &str,
    ref_name: &str,
    platform: &str,
    build_type: &str,
    fast_build: &str,
    lean_build: &str,
    optimize_for_size: &str,
    next_iteration: u32,
    runner_label: &str,
    timeout_minutes: &str,
    fork_ref: &str,
) -> Vec<String> {
    let mut args = vec![
        "workflow".to_string(),
        "run".to_string(),
        "android_27.lts.yaml".to_string(),
        "--repo".to_string(),
        repo.to_string(),
        "--ref".to_string(),
        ref_name.to_string(),
        "-f".to_string(),
        format!("platform={platform}"),
        "-f".to_string(),
        format!("build_type={build_type}"),
        "-f".to_string(),
        format!("fast_build={fast_build}"),
        "-f".to_string(),
        format!("lean_build={lean_build}"),
        "-f".to_string(),
        format!("optimize_for_size={optimize_for_size}"),
        "-f".to_string(),
        format!("run_iteration={next_iteration}"),
    ];
    if !runner_label.is_empty() {
        args.push("-f".to_string());
        args.push(format!("runner_label={runner_label}"));
    }
    if !timeout_minutes.is_empty() {
        args.push("-f".to_string());
        args.push(format!("timeout_minutes={timeout_minutes}"));
    }
    if !fork_ref.is_empty() {
        args.push("-f".to_string());
        args.push(format!("source_ref={fork_ref}"));
    }
    args
}

pub fn run_from_env() -> Result<i32, String> {
    let now = SystemTime::now()
        .duration_since(UNIX_EPOCH)
        .map_err(|e| format!("System clock error: {e}"))?
        .as_secs();
    let start_time: u64 = env::var("START_TIME")
        .ok()
        .and_then(|v| v.parse().ok())
        .unwrap_or(now);
    let duration = now.saturating_sub(start_time);

    let exit_code = env::var("NINJA_EXIT_CODE").unwrap_or_default();
    let exit_display = if exit_code.is_empty() {
        "unset"
    } else {
        exit_code.as_str()
    };
    println!("Total elapsed time: {duration}s (NINJA_EXIT_CODE={exit_display})");

    if exit_code != "124" {
        println!("Build did not stop due to safety timeout; halting without auto-resume.");
        return Ok(0);
    }

    let current_iter_raw = env::var("CURRENT_ITER").unwrap_or_default();
    let iteration: u32 = if current_iter_raw.is_empty() {
        1
    } else {
        current_iter_raw
            .parse()
            .map_err(|e| format!("Invalid CURRENT_ITER '{current_iter_raw}': {e}"))?
    };
    let next_iteration = iteration + 1;
    println!("Current iteration: {iteration}, Next iteration: {next_iteration}");

    if iteration >= MAX_ITERATIONS {
        return Err(format!(
            "Maximum auto-resume limit ({MAX_ITERATIONS} iterations) reached. Halting to prevent infinite loop."
        ));
    }

    let repo = env::var("REPO").map_err(|_| "Missing REPO env var".to_string())?;
    let ref_name = env::var("REF_NAME").map_err(|_| "Missing REF_NAME env var".to_string())?;
    let platform = env::var("PLATFORM").map_err(|_| "Missing PLATFORM env var".to_string())?;
    let build_type = env::var("BUILD_TYPE").map_err(|_| "Missing BUILD_TYPE env var".to_string())?;
    let fast_build = env::var("FAST_BUILD").map_err(|_| "Missing FAST_BUILD env var".to_string())?;
    let lean_build = env::var("LEAN_BUILD").map_err(|_| "Missing LEAN_BUILD env var".to_string())?;
    let optimize_for_size = env::var("OPTIMIZE_FOR_SIZE")
        .map_err(|_| "Missing OPTIMIZE_FOR_SIZE env var".to_string())?;
    let runner_label = env::var("RUNNER_LABEL").unwrap_or_default();
    let timeout_minutes = env::var("TIMEOUT_MINUTES").unwrap_or_default();
    let fork_ref = env::var("FORK_REF").unwrap_or_default();

    println!(
        "====> Safety timeout reached before completion. Dispatching iteration {next_iteration} with saved caches..."
    );

    let gh_args = build_gh_args(
        &repo,
        &ref_name,
        &platform,
        &build_type,
        &fast_build,
        &lean_build,
        &optimize_for_size,
        next_iteration,
        &runner_label,
        &timeout_minutes,
        &fork_ref,
    );

    run_with_retry(3, 5, "gh", &gh_args)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn includes_optional_inputs_only_when_non_empty() {
        let args = build_gh_args(
            "owner/repo",
            "main",
            "android-arm",
            "qa",
            "true",
            "false",
            "false",
            2,
            "ubuntu-22.04",
            "",
            "my-branch",
        );
        assert!(args.contains(&"run_iteration=2".to_string()));
        assert!(args.contains(&"runner_label=ubuntu-22.04".to_string()));
        assert!(args.contains(&"source_ref=my-branch".to_string()));
        assert!(!args.iter().any(|a| a.starts_with("timeout_minutes=")));
    }
}

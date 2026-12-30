use std::process::Command;
use std::thread;
use std::time::Duration;

pub fn run_with_retry(
    attempts: u32,
    delay_secs: u64,
    program: &str,
    args: &[String],
) -> Result<i32, String> {
    if attempts == 0 {
        return Err("attempts must be >= 1".to_string());
    }

    let mut last_code = 1;
    for i in 1..=attempts {
        let status = Command::new(program)
            .args(args)
            .status()
            .map_err(|e| format!("Failed to execute '{program}': {e}"))?;

        if status.success() {
            return Ok(0);
        }

        last_code = status.code().unwrap_or(1);
        if i == attempts {
            return Ok(last_code);
        }

        eprintln!("retry {i}/{attempts} failed (rc={last_code}); sleeping {delay_secs}s...");
        thread::sleep(Duration::from_secs(delay_secs));
    }

    Ok(last_code)
}

pub fn run_cli(args: &[String]) -> Result<i32, String> {
    if args.len() < 3 {
        return Err("Usage: retry <attempts> <delay_secs> <cmd> [args...]".to_string());
    }

    let attempts: u32 = args[0]
        .parse()
        .map_err(|e| format!("Invalid attempts '{}': {e}", args[0]))?;
    let delay_secs: u64 = args[1]
        .parse()
        .map_err(|e| format!("Invalid delay '{}': {e}", args[1]))?;
    let program = &args[2];
    let cmd_args = &args[3..];

    run_with_retry(attempts, delay_secs, program, cmd_args)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn rejects_zero_attempts() {
        let err = run_with_retry(0, 0, "true", &[]).unwrap_err();
        assert!(err.contains("attempts"));
    }

    #[test]
    fn returns_zero_on_success() {
        let code = run_with_retry(2, 0, "true", &[]).unwrap();
        assert_eq!(code, 0);
    }

    #[test]
    fn returns_nonzero_after_exhausting_attempts() {
        let code = run_with_retry(2, 0, "false", &[]).unwrap();
        assert_ne!(code, 0);
    }
}

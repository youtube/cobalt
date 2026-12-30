mod auto_resume;
mod branding;
mod fs_ops;
mod gn_args;
mod patch;
mod retry;

use std::env;
use std::path::Path;
use std::process::ExitCode;

fn print_usage() {
    eprintln!(
        "Usage: cobalt-build-helper <subcommand> [args...]

Subcommands:
  retry <attempts> <delay_secs> <cmd> [args...]
  branding [--src-dir <dir>]
  patch [--src-dir <dir>]
  gn-args <out_dir> <platform> <build_type> <fast_build> <lean_build> <optimize_for_size> <mem_gb>
  build-plan <mem_gb> <nproc> <fast_build> <timeout_minutes>
  auto-resume
  clean-out-cache <src_out_dir> <dst_dir>
  normalize-mtimes [root]"
    );
}

fn parse_src_dir(args: &[String]) -> Result<&Path, String> {
    match args {
        [] => Ok(Path::new("src")),
        [flag, dir] if flag == "--src-dir" => Ok(Path::new(dir)),
        _ => Err(format!("Unexpected arguments: {:?}", args)),
    }
}

fn run() -> Result<i32, String> {
    let args: Vec<String> = env::args().collect();
    if let Some(argv0) = args.first() {
        if Path::new(argv0)
            .file_name()
            .and_then(|s| s.to_str())
            == Some("retry")
        {
            return retry::run_cli(&args[1..]);
        }
    }

    if args.len() < 2 {
        print_usage();
        return Ok(2);
    }

    let cmd = args[1].as_str();
    let rest = &args[2..];

    match cmd {
        "retry" => retry::run_cli(rest),
        "branding" => {
            let src_dir = parse_src_dir(rest)?;
            branding::run(src_dir)?;
            Ok(0)
        }
        "patch" => {
            let src_dir = parse_src_dir(rest)?;
            patch::run(src_dir)?;
            Ok(0)
        }
        "gn-args" => {
            gn_args::run_cli(rest)?;
            Ok(0)
        }
        "build-plan" => {
            gn_args::run_build_plan_cli(rest)?;
            Ok(0)
        }
        "auto-resume" => auto_resume::run_from_env(),
        "clean-out-cache" => {
            fs_ops::clean_out_cache_cli(rest)?;
            Ok(0)
        }
        "normalize-mtimes" => {
            let root = match rest {
                [] => Path::new("src"),
                [p] => Path::new(p),
                _ => return Err(format!("Unexpected arguments: {:?}", rest)),
            };
            fs_ops::normalize_mtimes(root)?;
            Ok(0)
        }
        "-h" | "--help" | "help" => {
            print_usage();
            Ok(0)
        }
        other => {
            print_usage();
            Err(format!("Unknown subcommand: {other}"))
        }
    }
}

fn main() -> ExitCode {
    match run() {
        Ok(code) => {
            let clamped = code.clamp(0, 255) as u8;
            ExitCode::from(clamped)
        }
        Err(err) => {
            eprintln!("::error::{err}");
            ExitCode::FAILURE
        }
    }
}

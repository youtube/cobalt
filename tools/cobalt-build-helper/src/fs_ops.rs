use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

const DETERMINISTIC_TOUCH_STAMP: &str = "202601010000";

const OUT_CACHE_REMOVE: &[&str] = &[
    "ninja.log",
    "stale_args.gn",
    ".needs_gn_gen",
    "apks",
    "lib.unstripped",
    "exe.unstripped",
];

pub fn touch_deterministic_files(files: &[PathBuf]) -> Result<(), String> {
    let existing: Vec<&PathBuf> = files
        .iter()
        .filter(|p| p.symlink_metadata().is_ok())
        .collect();
    if existing.is_empty() {
        return Ok(());
    }

    let mut cmd = Command::new("touch");
    cmd.args(["-h", "-t", DETERMINISTIC_TOUCH_STAMP]);
    for p in existing {
        cmd.arg(p);
    }

    let status = cmd
        .status()
        .map_err(|e| format!("Failed to invoke touch: {e}"))?;
    if !status.success() {
        return Err(format!("touch exited with status {status}"));
    }
    Ok(())
}

pub fn normalize_mtimes(root: &Path) -> Result<(), String> {
    if !root.exists() {
        return Ok(());
    }
    let out_dir = root.join("out");
    let status = Command::new("find")
        .arg(root)
        .arg("(")
        .arg("-path")
        .arg(&out_dir)
        .args(["-o", "-name", ".git", ")", "-prune", "-o", "-type", "f", "-exec", "touch", "-h", "-t", DETERMINISTIC_TOUCH_STAMP, "{}", "+"])
        .status()
        .map_err(|e| format!("Failed to normalize mtimes: {e}"))?;
    if !status.success() {
        return Err(format!("find/touch exited with status {status}"));
    }
    Ok(())
}

fn remove_map_files(dir: &Path) -> Result<(), String> {
    let entries = fs::read_dir(dir)
        .map_err(|e| format!("Failed to read directory {}: {e}", dir.display()))?;
    for entry in entries {
        let entry = entry.map_err(|e| format!("Failed to read dir entry: {e}"))?;
        let path = entry.path();
        let file_type = entry
            .file_type()
            .map_err(|e| format!("Failed to inspect {}: {e}", path.display()))?;
        if file_type.is_dir() {
            remove_map_files(&path)?;
        } else if path.extension().and_then(|s| s.to_str()) == Some("map") {
            fs::remove_file(&path)
                .map_err(|e| format!("Failed to delete {}: {e}", path.display()))?;
        }
    }
    Ok(())
}

pub fn clean_out_cache(src: &Path, dst: &Path) -> Result<(), String> {
    if !src.is_dir() {
        return Ok(());
    }

    for rel in OUT_CACHE_REMOVE {
        let target = src.join(rel);
        if let Ok(meta) = target.symlink_metadata() {
            if meta.is_dir() {
                fs::remove_dir_all(&target)
                    .map_err(|e| format!("Failed to remove dir {}: {e}", target.display()))?;
            } else {
                fs::remove_file(&target)
                    .map_err(|e| format!("Failed to remove file {}: {e}", target.display()))?;
            }
        }
    }

    remove_map_files(src)?;

    if let Ok(meta) = dst.symlink_metadata() {
        if meta.is_dir() {
            fs::remove_dir_all(dst)
                .map_err(|e| format!("Failed to remove {}: {e}", dst.display()))?;
        } else {
            fs::remove_file(dst)
                .map_err(|e| format!("Failed to remove {}: {e}", dst.display()))?;
        }
    }

    if let Some(parent) = dst.parent() {
        fs::create_dir_all(parent)
            .map_err(|e| format!("Failed to create {}: {e}", parent.display()))?;
    }

    fs::rename(src, dst).map_err(|e| {
        format!(
            "Failed to move {} to {}: {e}",
            src.display(),
            dst.display()
        )
    })?;

    let output = Command::new("du").args(["-sh"]).arg(dst).output();
    let size = output
        .ok()
        .filter(|o| o.status.success())
        .and_then(|o| String::from_utf8(o.stdout).ok())
        .and_then(|s| s.split_whitespace().next().map(str::to_string))
        .unwrap_or_else(|| "unknown".to_string());

    println!("Moved {} to {} ({size})", src.display(), dst.display());
    Ok(())
}

pub fn clean_out_cache_cli(args: &[String]) -> Result<(), String> {
    if args.len() != 2 {
        return Err("Usage: clean-out-cache <src_out_dir> <dst_dir>".to_string());
    }
    clean_out_cache(Path::new(&args[0]), Path::new(&args[1]))
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::env;

    #[test]
    fn cleans_artifacts_and_moves_dir() {
        let base = env::temp_dir().join(format!("cobalt-cache-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&base);
        let src = base.join("src_out");
        let dst = base.join("out_cache/target");

        fs::create_dir_all(src.join("apks")).unwrap();
        fs::create_dir_all(src.join("nested")).unwrap();
        fs::write(src.join("ninja.log"), "log").unwrap();
        fs::write(src.join("apks/Cobalt.apk"), "apk").unwrap();
        fs::write(src.join("nested/foo.map"), "map").unwrap();
        fs::write(src.join("nested/foo.o"), "obj").unwrap();

        clean_out_cache(&src, &dst).unwrap();

        assert!(!src.exists());
        assert!(!dst.join("ninja.log").exists());
        assert!(!dst.join("apks").exists());
        assert!(!dst.join("nested/foo.map").exists());
        assert!(dst.join("nested/foo.o").exists());

        let _ = fs::remove_dir_all(&base);
    }
}

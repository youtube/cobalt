use image::imageops::FilterType;
use image::{ImageFormat, RgbaImage};
use std::env;
use std::fs;
use std::io::Cursor;
use std::path::Path;
use std::process::{Command, Stdio};
use std::thread;

const ASSETS: &[&str] = &[
    "branding/tizentube-icon.png",
    "cobalt/shell/android/java/res/drawable-xhdpi/app_banner.png",
];

const MIPMAP_SIZES: &[(&str, u32)] = &[
    ("mipmap-mdpi", 48),
    ("mipmap-hdpi", 72),
    ("mipmap-xhdpi", 96),
    ("mipmap-xxhdpi", 144),
    ("mipmap-xxxhdpi", 192),
];

fn write_if_changed(target: &Path, data: &[u8]) -> Result<(), String> {
    if let Some(parent) = target.parent() {
        fs::create_dir_all(parent)
            .map_err(|e| format!("Failed to create directory {}: {e}", parent.display()))?;
    }
    if target.is_file() {
        if let Ok(existing) = fs::read(target) {
            if existing == data {
                return Ok(());
            }
        }
    }
    fs::write(target, data)
        .map_err(|e| format!("Failed to write {}: {e}", target.display()))
}

fn fetch_optional_assets(src_dir: &Path) -> Result<(), String> {
    let gh_token = env::var("GH_TOKEN").unwrap_or_default();
    let api_url = env::var("API_URL").unwrap_or_default();
    let repo = env::var("REPO").unwrap_or_default();
    let git_ref = env::var("REF").unwrap_or_default();

    if gh_token.is_empty() || api_url.is_empty() || repo.is_empty() || git_ref.is_empty() {
        println!("Skipping optional branding asset download (GitHub API env vars not set)");
        return Ok(());
    }

    let pid = std::process::id();
    let results: Vec<Result<(), String>> = thread::scope(|scope| {
        let handles: Vec<_> = ASSETS
            .iter()
            .enumerate()
            .map(|(idx, asset)| {
                let target = src_dir.join(asset);
                let url = format!("{api_url}/repos/{repo}/contents/{asset}?ref={git_ref}");
                let auth = format!("Authorization: Bearer {gh_token}");
                let tmp = env::temp_dir().join(format!("cobalt-asset-{pid}-{idx}.tmp"));

                scope.spawn(move || {
                    if let Some(parent) = target.parent() {
                        fs::create_dir_all(parent).map_err(|e| {
                            format!("Failed to create directory {}: {e}", parent.display())
                        })?;
                    }

                    let status = Command::new("curl")
                        .args([
                            "-fsSL",
                            "--retry",
                            "3",
                            "-H",
                            "Accept: application/vnd.github.raw",
                            "-H",
                            &auth,
                            &url,
                            "-o",
                        ])
                        .arg(&tmp)
                        .stdout(Stdio::null())
                        .stderr(Stdio::null())
                        .status();

                    match status {
                        Ok(st) if st.success() => {
                            let new_bytes = fs::read(&tmp)
                                .map_err(|e| format!("Failed to read temp asset: {e}"))?;
                            let _ = fs::remove_file(&tmp);
                            write_if_changed(&target, &new_bytes)?;
                        }
                        _ => {
                            let _ = fs::remove_file(&tmp);
                            println!("Optional branding asset not present in repository: {asset}");
                        }
                    }

                    Ok(())
                })
            })
            .collect();

        handles
            .into_iter()
            .map(|h| h.join().map_err(|_| "Asset download thread panicked".to_string())?)
            .collect()
    });

    for res in results {
        res?;
    }

    Ok(())
}

fn encode_png(img: &RgbaImage) -> Result<Vec<u8>, String> {
    let mut buf = Vec::new();
    img.write_to(&mut Cursor::new(&mut buf), ImageFormat::Png)
        .map_err(|e| format!("Failed to encode PNG: {e}"))?;
    Ok(buf)
}

pub fn process_images(src_dir: &Path) -> Result<(), String> {
    let banner = src_dir.join("cobalt/shell/android/java/res/drawable-xhdpi/app_banner.png");
    let banner_empty = match fs::metadata(&banner) {
        Ok(meta) => !meta.is_file() || meta.len() == 0,
        Err(_) => true,
    };
    if banner_empty {
        let blank = RgbaImage::new(320, 180);
        let bytes = encode_png(&blank)?;
        write_if_changed(&banner, &bytes)?;
    }

    let source = src_dir.join("branding/tizentube-icon.png");
    if source.is_file() {
        let root = src_dir.join("cobalt/shell/android/java/res");
        let rgba = image::open(&source)
            .map_err(|e| format!("Failed to open {}: {e}", source.display()))?
            .to_rgba8();

        for (dir, size) in MIPMAP_SIZES {
            let resized = image::imageops::resize(&rgba, *size, *size, FilterType::Lanczos3);
            let bytes = encode_png(&resized)?;
            write_if_changed(&root.join(dir).join("ic_app.png"), &bytes)?;
        }
    }

    Ok(())
}

pub fn run(src_dir: &Path) -> Result<(), String> {
    fetch_optional_assets(src_dir)?;
    process_images(src_dir)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn generates_blank_banner_and_resized_icons() {
        let dir = env::temp_dir().join(format!("cobalt-branding-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);
        let icon = dir.join("branding/tizentube-icon.png");
        fs::create_dir_all(icon.parent().unwrap()).unwrap();
        let src_img = RgbaImage::from_pixel(256, 256, image::Rgba([255, 0, 0, 255]));
        fs::write(&icon, encode_png(&src_img).unwrap()).unwrap();

        process_images(&dir).unwrap();

        let banner = dir.join("cobalt/shell/android/java/res/drawable-xhdpi/app_banner.png");
        let banner_img = image::open(&banner).unwrap();
        assert_eq!(banner_img.width(), 320);
        assert_eq!(banner_img.height(), 180);

        for (mipmap, size) in MIPMAP_SIZES {
            let out = dir
                .join("cobalt/shell/android/java/res")
                .join(mipmap)
                .join("ic_app.png");
            let img = image::open(&out).unwrap();
            assert_eq!(img.width(), *size);
            assert_eq!(img.height(), *size);
        }

        let _ = fs::remove_dir_all(&dir);
    }
}

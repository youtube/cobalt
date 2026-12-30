use crate::fs_ops::touch_deterministic_files;
use std::fs;
use std::path::{Path, PathBuf};

const BRANDING_RESOURCES: &[&str] = &[
    "java/res/drawable-xhdpi/app_banner.png",
    "java/res/mipmap-hdpi/ic_app.png",
    "java/res/mipmap-mdpi/ic_app.png",
    "java/res/mipmap-xhdpi/ic_app.png",
    "java/res/mipmap-xxhdpi/ic_app.png",
    "java/res/mipmap-xxxhdpi/ic_app.png",
];

const CSP_ALLOW_DOMAINS: &[&str] = &[
    "sponsorblock.inf.re",
    "sponsor.ajay.app",
    "dearrow-thumb.ajay.app",
    "cdn.jsdelivr.net",
];

const CSP_CANDIDATES: &[&str] = &[
    "third_party/blink/renderer/core/frame/csp/content_security_policy.cc",
    "cobalt/csp/directive_list.cc",
];

const DOCUMENT_CANDIDATES: &[&str] = &[
    "third_party/blink/renderer/core/dom/document.cc",
    "cobalt/dom/document.cc",
];

const USERSCRIPT_URL: &str =
    "https://cdn.jsdelivr.net/npm/@foxreis/tizentube/dist/userScript.js";

fn read_text(path: &Path) -> Result<String, String> {
    fs::read_to_string(path).map_err(|e| format!("Failed to read {}: {e}", path.display()))
}

fn write_text(path: &Path, content: &str) -> Result<(), String> {
    fs::write(path, content).map_err(|e| format!("Failed to write {}: {e}", path.display()))
}

pub fn patch_application_label(src_dir: &Path) -> Result<(), String> {
    let manifest = src_dir.join("cobalt/shell/android/shell_apk/AndroidManifest.xml.jinja2");
    if !manifest.is_file() {
        println!("Manifest template not found; leaving application label unchanged");
        return Ok(());
    }

    let text = read_text(&manifest)?;
    let old = "{% block application_label %}Cobalt Shell{% endblock %}";
    let new = "{% block application_label %}TizenTube{% endblock %}";
    if text.contains(new) {
        println!("Application label already TizenTube");
    } else if text.contains(old) {
        write_text(&manifest, &text.replacen(old, new, 1))?;
        println!("Patched application label: Cobalt Shell -> TizenTube");
    } else {
        println!("::warning::application_label anchor not found; leaving unchanged");
    }
    Ok(())
}

pub fn patch_resource_list(src_dir: &Path) -> Result<(), String> {
    let build_gn = src_dir.join("cobalt/shell/android/BUILD.gn");
    if !build_gn.is_file() {
        return Ok(());
    }

    let text = read_text(&build_gn)?;
    let anchor = "    \"java/res/values/colors.xml\",\n";
    let parent = build_gn.parent().unwrap_or(src_dir);
    let missing: Vec<&str> = BRANDING_RESOURCES
        .iter()
        .copied()
        .filter(|entry| parent.join(entry).is_file() && !text.contains(&format!("\"{entry}\"")))
        .collect();

    if !missing.is_empty() {
        if text.contains(anchor) {
            let mut insertion = String::new();
            for entry in missing {
                insertion.push_str(&format!("    \"{entry}\",\n"));
            }
            insertion.push_str(anchor);
            write_text(&build_gn, &text.replacen(anchor, &insertion, 1))?;
        } else {
            println!("::warning::BUILD.gn anchor not found; branding resources not added");
        }
    }
    Ok(())
}

pub fn patch_csp_allowlist(src_dir: &Path) -> Result<(), String> {
    for candidate in CSP_CANDIDATES {
        let p = src_dir.join(candidate);
        if !p.is_file() {
            continue;
        }
        let text = read_text(&p)?;
        let missing: Vec<&str> = CSP_ALLOW_DOMAINS
            .iter()
            .copied()
            .filter(|d| !text.contains(&format!("\"{d}\"")))
            .collect();
        if !missing.is_empty() {
            let pos = text
                .find("ContentSecurityPolicy::AllowFromSource(")
                .or_else(|| text.find("AllowFromSource("));
            if let Some(pos) = pos {
                if let Some(rel_brace) = text[pos..].find('{') {
                    let bp = pos + rel_brace;
                    let mut block = String::from("\n  static const char* const kAllowList[] = {\n");
                    for d in missing {
                        block.push_str(&format!("    \"{d}\",\n"));
                    }
                    block.push_str(
                        "  };\n  for (const char* host : kAllowList) { if (url.Host() == host) return true; }\n",
                    );
                    let mut updated = String::with_capacity(text.len() + block.len());
                    updated.push_str(&text[..bp + 1]);
                    updated.push_str(&block);
                    updated.push_str(&text[bp + 1..]);
                    write_text(&p, &updated)?;
                }
            }
        }
        break;
    }
    Ok(())
}

pub fn patch_userscript_injection(src_dir: &Path) -> Result<(), String> {
    for candidate in DOCUMENT_CANDIDATES {
        let p = src_dir.join(candidate);
        if !p.is_file() {
            continue;
        }
        let text = read_text(&p)?;
        if text.contains("tizentube-userscript") {
            break;
        }
        for fn_name in ["Document::ImplicitClose()", "DispatchOnLoadEvent()"] {
            if let Some(pos) = text.find(fn_name) {
                if let Some(rel_brace) = text[pos..].find('{') {
                    let bp = pos + rel_brace;
                    let snippet = format!(
                        "\n  if (!getElementById(AtomicString(\"tizentube-userscript\"))) {{ \
Element* script_el = CreateRawElement(html_names::kScriptTag); \
script_el->setAttribute(html_names::kIdAttr, AtomicString(\"tizentube-userscript\")); \
script_el->setAttribute(html_names::kAsyncAttr, AtomicString(\"true\")); \
script_el->setAttribute(html_names::kSrcAttr, AtomicString(\"{USERSCRIPT_URL}\")); \
if (head()) {{ head()->AppendChild(script_el); }} }}\n"
                    );
                    let mut updated = String::with_capacity(text.len() + snippet.len());
                    updated.push_str(&text[..bp + 1]);
                    updated.push_str(&snippet);
                    updated.push_str(&text[bp + 1..]);
                    write_text(&p, &updated)?;
                    break;
                }
            }
        }
        break;
    }
    Ok(())
}

fn collect_patched_files(src_dir: &Path) -> Vec<PathBuf> {
    let mut files = vec![
        src_dir.join("cobalt/shell/android/shell_apk/AndroidManifest.xml.jinja2"),
        src_dir.join("cobalt/shell/android/BUILD.gn"),
        src_dir.join("cobalt/shell/android/java/res/drawable-xhdpi/app_banner.png"),
        src_dir.join("third_party/blink/renderer/core/frame/csp/content_security_policy.cc"),
        src_dir.join("cobalt/csp/directive_list.cc"),
        src_dir.join("third_party/blink/renderer/core/dom/document.cc"),
        src_dir.join("cobalt/dom/document.cc"),
    ];
    let res_root = src_dir.join("cobalt/shell/android/java/res");
    for mipmap in [
        "mipmap-mdpi",
        "mipmap-hdpi",
        "mipmap-xhdpi",
        "mipmap-xxhdpi",
        "mipmap-xxxhdpi",
    ] {
        files.push(res_root.join(mipmap).join("ic_app.png"));
    }
    files
}

pub fn run(src_dir: &Path) -> Result<(), String> {
    patch_application_label(src_dir)?;
    patch_resource_list(src_dir)?;
    patch_csp_allowlist(src_dir)?;
    patch_userscript_injection(src_dir)?;
    let files = collect_patched_files(src_dir);
    touch_deterministic_files(&files)?;
    Ok(())
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::env;

    #[test]
    fn patches_are_idempotent() {
        let dir = env::temp_dir().join(format!("cobalt-patch-test-{}", std::process::id()));
        let _ = fs::remove_dir_all(&dir);

        let manifest = dir.join("cobalt/shell/android/shell_apk/AndroidManifest.xml.jinja2");
        fs::create_dir_all(manifest.parent().unwrap()).unwrap();
        fs::write(&manifest, "{% block application_label %}Cobalt Shell{% endblock %}").unwrap();

        let build_gn = dir.join("cobalt/shell/android/BUILD.gn");
        fs::write(&build_gn, "sources = [\n    \"java/res/values/colors.xml\",\n]\n").unwrap();
        let banner = dir.join("cobalt/shell/android/java/res/drawable-xhdpi/app_banner.png");
        fs::create_dir_all(banner.parent().unwrap()).unwrap();
        fs::write(&banner, b"png").unwrap();

        let csp = dir.join("cobalt/csp/directive_list.cc");
        fs::create_dir_all(csp.parent().unwrap()).unwrap();
        fs::write(&csp, "bool DirectiveList::AllowFromSource(const URL& url) {\n  return false;\n}").unwrap();

        let doc = dir.join("cobalt/dom/document.cc");
        fs::create_dir_all(doc.parent().unwrap()).unwrap();
        fs::write(&doc, "void Document::DispatchOnLoadEvent() {\n}").unwrap();

        run(&dir).unwrap();
        let m1 = fs::read_to_string(&manifest).unwrap();
        let g1 = fs::read_to_string(&build_gn).unwrap();
        let c1 = fs::read_to_string(&csp).unwrap();
        let d1 = fs::read_to_string(&doc).unwrap();

        run(&dir).unwrap();
        assert_eq!(m1, fs::read_to_string(&manifest).unwrap());
        assert_eq!(g1, fs::read_to_string(&build_gn).unwrap());
        assert_eq!(c1, fs::read_to_string(&csp).unwrap());
        assert_eq!(d1, fs::read_to_string(&doc).unwrap());

        assert!(m1.contains("TizenTube"));
        assert!(g1.contains("\"java/res/drawable-xhdpi/app_banner.png\""));
        assert!(c1.contains("\"sponsorblock.inf.re\""));
        assert!(d1.contains("tizentube-userscript"));

        let _ = fs::remove_dir_all(&dir);
    }
}

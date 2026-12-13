//! Updating ViceHA Setup itself from the latest GitHub release.
//!
//! Setup asks GitHub's API for the latest release of the ViceHA repository (that request carries nothing about you,
//! only "ViceHA-Setup" as the program's name). When that release is newer, Setup shows it, and only when you click
//! Update does it download `ViceHA-Setup.exe` and `ViceHA-Setup.exe.sha256` from that release over HTTPS, check the
//! SHA-256, put the new exe in place of the running one (the old one is kept as `<name>.old.exe` until the next
//! start) and start it. The new Setup carries the new ViceHA.asi; its Install page then updates the game's copy.

use sha2::{Digest, Sha256};
use std::path::PathBuf;

pub const REPO: &str = "dekiller82/ViceHA";
const ASSET: &str = "ViceHA-Setup.exe";

#[derive(Clone, Debug)]
pub struct Release {
    pub version: String,
    pub page: String,
    exe_url: String,
    sha_url: String,
}

/// "v1.2.3" or "1.2.3" to (1, 2, 3).
fn parse_version(s: &str) -> Option<(u32, u32, u32)> {
    let mut it = s.trim().trim_start_matches(['v', 'V']).split(['.', '-', '+']);
    Some((it.next()?.parse().ok()?, it.next()?.parse().ok()?, it.next().unwrap_or("0").parse().ok()?))
}

pub fn is_newer(latest: &str, current: &str) -> bool {
    matches!((parse_version(latest), parse_version(current)), (Some(l), Some(c)) if l > c)
}

/// Download links must point into this repository's releases (GitHub then redirects to its file storage).
fn trusted(url: &str) -> bool {
    url.starts_with(&format!("https://github.com/{REPO}/releases/download/"))
}

/// Reads the API's answer for the latest release. Ok(None): no usable Setup in it.
fn parse_release(json: &[u8]) -> Result<Option<Release>, String> {
    let v: serde_json::Value = serde_json::from_slice(json).map_err(|_| "GitHub's answer wasn't readable.".to_string())?;
    if v["draft"].as_bool() == Some(true) || v["prerelease"].as_bool() == Some(true) {
        return Ok(None);
    }
    let Some(tag) = v["tag_name"].as_str() else { return Ok(None) };
    let assets = v["assets"].as_array().cloned().unwrap_or_default();
    let url = |name: &str| {
        assets
            .iter()
            .find(|a| a["name"].as_str() == Some(name))
            .and_then(|a| a["browser_download_url"].as_str())
            .filter(|u| trusted(u))
            .map(str::to_string)
    };
    let (Some(exe_url), Some(sha_url)) = (url(ASSET), url(&format!("{ASSET}.sha256"))) else { return Ok(None) };
    Ok(Some(Release {
        version: tag.trim_start_matches(['v', 'V']).to_string(),
        page: v["html_url"].as_str().unwrap_or("").to_string(),
        exe_url,
        sha_url,
    }))
}

/// The latest release, when it is newer than this Setup.
pub fn check(current: &str) -> Result<Option<Release>, String> {
    let body = http_get(&format!("https://api.github.com/repos/{REPO}/releases/latest"), 1 << 20, true)?;
    Ok(parse_release(&body)?.filter(|r| is_newer(&r.version, current)))
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|b| format!("{b:02x}")).collect()
}

/// Downloads the new Setup, checks it, swaps it in for the running exe and starts it. On success this doesn't return.
pub fn apply(r: &Release) -> Result<(), String> {
    let sums = http_get(&r.sha_url, 4096, false)?;
    let want = String::from_utf8_lossy(&sums).split_whitespace().next().unwrap_or("").to_ascii_lowercase();
    if want.len() != 64 {
        return Err("The release's checksum file isn't readable.".into());
    }
    let exe_bytes = http_get(&r.exe_url, 64 << 20, false)?;
    if hex(&Sha256::digest(&exe_bytes)) != want {
        return Err("The download doesn't match the release's checksum, so it wasn't used. Try again later.".into());
    }
    if exe_bytes.get(..2) != Some(b"MZ") {
        return Err("The download isn't a Windows program.".into());
    }
    let exe = std::env::current_exe().map_err(|e| format!("Can't find this program's file: {e}"))?;
    swap_in(&exe, &exe_bytes)?;
    std::process::Command::new(&exe)
        .arg("--updated")
        .spawn()
        .map_err(|e| format!("Updated, but couldn't start the new version ({e}). Start it again yourself."))?;
    std::process::exit(0);
}

/// Puts `bytes` in place of `exe` (which may be running), keeping the old one as `<name>.old.exe`.
fn swap_in(exe: &std::path::Path, exe_bytes: &[u8]) -> Result<(), String> {
    let new = sibling(exe, "new");
    let old = sibling(&exe, "old");
    std::fs::write(&new, exe_bytes)
        .map_err(|e| format!("Can't write next to {} ({e}). Download the new Setup from the release page instead.", exe.display()))?;
    let _ = std::fs::remove_file(&old);
    // A running exe can be renamed, not overwritten.
    std::fs::rename(exe, &old).map_err(|e| {
        let _ = std::fs::remove_file(&new);
        format!("Can't replace this program's file ({e}).")
    })?;
    if let Err(e) = std::fs::rename(&new, exe) {
        let _ = std::fs::rename(&old, exe);
        return Err(format!("Can't put the new version in place ({e})."));
    }
    Ok(())
}

/// `ViceHA-Setup.exe` -> `ViceHA-Setup.old.exe`.
fn sibling(exe: &std::path::Path, tag: &str) -> PathBuf {
    let stem = exe.file_stem().unwrap_or_default().to_string_lossy();
    exe.with_file_name(format!("{stem}.{tag}.exe"))
}

/// Removes the previous version left by an update (it may still be closing, so this tries for a few seconds).
pub fn clean_old() {
    let Ok(exe) = std::env::current_exe() else { return };
    let old = sibling(&exe, "old");
    if !old.exists() {
        return;
    }
    std::thread::spawn(move || {
        for _ in 0..20 {
            if std::fs::remove_file(&old).is_ok() || !old.exists() {
                return;
            }
            std::thread::sleep(std::time::Duration::from_millis(500));
        }
    });
}

/// HTTPS GET through Windows' own HTTP stack (WinHTTP: the system's proxy settings and certificate checks).
/// Follows redirects. Fails above `max` bytes.
fn http_get(url: &str, max: usize, api: bool) -> Result<Vec<u8>, String> {
    use windows_sys::Win32::Networking::WinHttp::*;
    let rest = url.strip_prefix("https://").ok_or("Only https links are used.")?;
    let (host, path) = rest.split_at(rest.find('/').unwrap_or(rest.len()));
    let path = if path.is_empty() { "/" } else { path };
    let w = |s: &str| s.encode_utf16().chain(std::iter::once(0)).collect::<Vec<u16>>();
    let (agent, host_w, path_w, get) = (w("ViceHA-Setup"), w(host), w(path), w("GET"));
    let headers = w(if api { "Accept: application/vnd.github+json\r\nX-GitHub-Api-Version: 2022-11-28" } else { "Accept: */*" });

    struct H(*mut core::ffi::c_void);
    impl Drop for H {
        fn drop(&mut self) {
            if !self.0.is_null() {
                // SAFETY: a handle WinHTTP gave us, closed once.
                unsafe { WinHttpCloseHandle(self.0) };
            }
        }
    }
    let fail = |what: &str| Err(format!("Couldn't reach GitHub ({what}). Check your internet connection."));
    // SAFETY: WinHTTP calls with NUL-terminated wide strings that outlive them, and handles closed by H in reverse order.
    unsafe {
        let session = H(WinHttpOpen(agent.as_ptr(), WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, std::ptr::null(), std::ptr::null(), 0));
        if session.0.is_null() {
            return fail("open");
        }
        WinHttpSetTimeouts(session.0, 10_000, 10_000, 15_000, 30_000);
        let conn = H(WinHttpConnect(session.0, host_w.as_ptr(), INTERNET_DEFAULT_HTTPS_PORT, 0));
        if conn.0.is_null() {
            return fail("connect");
        }
        let req = H(WinHttpOpenRequest(
            conn.0,
            get.as_ptr(),
            path_w.as_ptr(),
            std::ptr::null(),
            std::ptr::null(),
            std::ptr::null(),
            WINHTTP_FLAG_SECURE,
        ));
        if req.0.is_null() {
            return fail("request");
        }
        WinHttpAddRequestHeaders(req.0, headers.as_ptr(), u32::MAX, WINHTTP_ADDREQ_FLAG_ADD);
        if WinHttpSendRequest(req.0, std::ptr::null(), 0, std::ptr::null(), 0, 0, 0) == 0
            || WinHttpReceiveResponse(req.0, std::ptr::null_mut()) == 0
        {
            return fail("send");
        }
        let mut status: u32 = 0;
        let mut len = 4u32;
        WinHttpQueryHeaders(
            req.0,
            WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
            std::ptr::null(),
            &mut status as *mut u32 as *mut core::ffi::c_void,
            &mut len,
            std::ptr::null_mut(),
        );
        if status == 404 {
            return Err("No release found (the repository may be private, or has no releases yet).".into());
        }
        if status != 200 {
            return Err(format!("GitHub answered {status}. Try again later."));
        }
        let mut out = Vec::new();
        let mut buf = vec![0u8; 64 * 1024];
        loop {
            let mut got = 0u32;
            if WinHttpReadData(req.0, buf.as_mut_ptr() as *mut core::ffi::c_void, buf.len() as u32, &mut got) == 0 {
                return fail("read");
            }
            if got == 0 {
                break;
            }
            out.extend_from_slice(&buf[..got as usize]);
            if out.len() > max {
                return Err("The download is bigger than expected, so it was stopped.".into());
            }
        }
        Ok(out)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn versions() {
        assert!(is_newer("v0.4.0", "0.3.0"));
        assert!(is_newer("1.0.0", "0.9.9"));
        assert!(is_newer("0.3.1", "0.3.0"));
        assert!(!is_newer("v0.3.0", "0.3.0"));
        assert!(!is_newer("0.2.9", "0.3.0"));
        assert!(!is_newer("nonsense", "0.3.0"));
    }

    #[test]
    fn release_json() {
        let ok = format!(
            r#"{{"tag_name":"v0.4.0","html_url":"https://github.com/{REPO}/releases/tag/v0.4.0","draft":false,"prerelease":false,
               "assets":[{{"name":"ViceHA-Setup.exe","browser_download_url":"https://github.com/{REPO}/releases/download/v0.4.0/ViceHA-Setup.exe"}},
                         {{"name":"ViceHA-Setup.exe.sha256","browser_download_url":"https://github.com/{REPO}/releases/download/v0.4.0/ViceHA-Setup.exe.sha256"}}]}}"#
        );
        let r = parse_release(ok.as_bytes()).unwrap().unwrap();
        assert_eq!(r.version, "0.4.0");
        // A link anywhere else is refused.
        let elsewhere = ok.replace(&format!("https://github.com/{REPO}/releases/download/v0.4.0/ViceHA-Setup.exe\""), "https://example.com/x.exe\"");
        assert!(parse_release(elsewhere.as_bytes()).unwrap().is_none());
        // No checksum file: no update.
        let no_sum = ok.replace("ViceHA-Setup.exe.sha256", "notes.txt");
        assert!(parse_release(no_sum.as_bytes()).unwrap().is_none());
        assert!(parse_release(ok.replace("\"prerelease\":false", "\"prerelease\":true").as_bytes()).unwrap().is_none());
    }

    #[test]
    fn swap_in_replaces_and_keeps_the_old_one() {
        let dir = std::env::temp_dir().join(format!("viceha-swap-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&dir);
        std::fs::create_dir_all(&dir).unwrap();
        let exe = dir.join("ViceHA-Setup.exe");
        std::fs::write(&exe, b"MZ old").unwrap();
        swap_in(&exe, b"MZ new").unwrap();
        assert_eq!(std::fs::read(&exe).unwrap(), b"MZ new");
        assert_eq!(std::fs::read(dir.join("ViceHA-Setup.old.exe")).unwrap(), b"MZ old");
        assert!(!dir.join("ViceHA-Setup.new.exe").exists());
        // A second update replaces the leftover old copy.
        swap_in(&exe, b"MZ newer").unwrap();
        assert_eq!(std::fs::read(dir.join("ViceHA-Setup.old.exe")).unwrap(), b"MZ new");
        let _ = std::fs::remove_dir_all(&dir);
    }

    #[test]
    fn sibling_names() {
        let p = std::path::Path::new(r"C:\x\ViceHA-Setup.exe");
        assert_eq!(sibling(p, "old"), std::path::Path::new(r"C:\x\ViceHA-Setup.old.exe"));
    }
}

#[cfg(test)]
mod live {
    /// Real HTTPS against GitHub (another public repo): `cargo test -- --ignored live`.
    #[test]
    #[ignore]
    fn live_github_api_and_redirected_download() {
        let body = super::http_get("https://api.github.com/repos/0x000NULL/vicehook/releases/latest", 1 << 20, true).unwrap();
        let v: serde_json::Value = serde_json::from_slice(&body).unwrap();
        println!("latest tag: {}", v["tag_name"]);
        let assets = v["assets"].as_array().unwrap();
        let small = assets.iter().filter(|a| a["size"].as_u64().unwrap_or(u64::MAX) < 8 << 20).min_by_key(|a| a["size"].as_u64()).unwrap();
        let url = small["browser_download_url"].as_str().unwrap();
        let got = super::http_get(url, 8 << 20, false).unwrap();
        println!("downloaded {} ({} bytes)", small["name"], got.len());
        assert_eq!(got.len() as u64, small["size"].as_u64().unwrap());
        // ViceHA's own repo is private for now: a clear message, not a crash.
        println!("ViceHA: {:?}", super::check("0.0.1").err());
    }
}

#[cfg(test)]
mod live_viceha {
    /// The real ViceHA release, as an older Setup sees it: `cargo test -- --ignored live_viceha --nocapture`.
    #[test]
    #[ignore]
    fn older_setup_finds_and_verifies_the_release() {
        use sha2::{Digest, Sha256};
        let r = super::check("0.0.1").unwrap().expect("a newer release");
        println!("found {} at {}", r.version, r.page);
        let sums = super::http_get(&r.sha_url, 4096, false).unwrap();
        let want = String::from_utf8_lossy(&sums).split_whitespace().next().unwrap().to_string();
        let exe = super::http_get(&r.exe_url, 64 << 20, false).unwrap();
        assert_eq!(super::hex(&Sha256::digest(&exe)), want);
        println!("downloaded {} bytes, SHA-256 matches", exe.len());
        assert!(super::check(env!("CARGO_PKG_VERSION")).unwrap().is_none(), "this version is the latest");
    }
}

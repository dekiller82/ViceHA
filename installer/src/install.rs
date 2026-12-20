//! Putting ViceHook, ViceHA.asi, ViceHA.manifest.ini and ViceHA.ini in the mods folder, and taking them out again.
//! Nothing is ever deleted: a file that would be replaced or removed is moved to mods\ViceHA-backup\<time>\ first.

use std::path::{Path, PathBuf};

pub static VICEHA_ASI: &[u8] = include_bytes!(env!("VICEHA_ASI"));
pub static VICEHOOK_DLL: &[u8] = include_bytes!(env!("VICEHOOK_DLL"));
pub const VICEHOOK_VERSION: &str = env!("VICEHOOK_VERSION");
/// ViceHook's and MinHook's licences, which ask to go along with every copy of ViceHook.dll.
pub static VICEHOOK_LICENSE: &[u8] = include_bytes!("../licenses/ViceHook-LICENSE.txt");

/// ViceHA.manifest.ini, read by ViceHook 0.21.0 and newer: the oldest ViceHook ViceHA runs on, and where its releases
/// are, so ViceHook's own update check (when the player turned it on) names a newer ViceHA too.
pub fn manifest_text() -> String {
    format!(
        "; Read by ViceHook (0.21.0 and newer). Written by ViceHA Setup.\r\n\
         [plugin]\r\n\
         min_vicehook = 0.9.0\r\n\
         version = {}\r\n\
         github = dekiller82/ViceHA\r\n\
         asset = ViceHA-Setup.exe\r\n",
        env!("CARGO_PKG_VERSION")
    )
}

#[derive(Clone, Debug, PartialEq)]
pub struct Settings {
    pub host: String,
    pub port: u16,
    pub username: String,
    pub password: String,
    pub discovery_prefix: String,
    pub topic: String,
    pub device_name: String,
    pub update_ms: u32,
    pub experimental: bool,
    pub notifications: bool,
    pub check_updates: bool,
    pub debug_key: u8, // 1..=12
}

impl Default for Settings {
    fn default() -> Self {
        Settings {
            host: "homeassistant.local".into(),
            port: 1883,
            username: String::new(),
            password: String::new(),
            discovery_prefix: "homeassistant".into(),
            topic: "viceha".into(),
            device_name: "GTA VI".into(),
            update_ms: 100,
            experimental: false,
            notifications: true,
            check_updates: true,
            debug_key: 8,
        }
    }
}

/// Reads an existing ViceHA.ini (missing keys keep their defaults).
pub fn read_settings(mods: &Path) -> Option<Settings> {
    let text = std::fs::read_to_string(mods.join("ViceHA.ini")).ok()?;
    let mut s = Settings::default();
    let mut section = String::new();
    for line in text.lines() {
        let line = line.trim();
        if line.starts_with(';') || line.is_empty() {
            continue;
        }
        if line.starts_with('[') && line.ends_with(']') {
            section = line[1..line.len() - 1].to_ascii_lowercase();
            continue;
        }
        let Some((k, v)) = line.split_once('=') else {
            continue;
        };
        let (k, v) = (k.trim().to_ascii_lowercase(), v.trim().to_string());
        match (section.as_str(), k.as_str()) {
            ("mqtt", "host") => s.host = v,
            ("mqtt", "port") => s.port = v.parse().unwrap_or(1883),
            ("mqtt", "username") => s.username = v,
            ("mqtt", "password") => s.password = v,
            ("homeassistant", "discovery_prefix") => s.discovery_prefix = v,
            ("homeassistant", "topic") => s.topic = v,
            ("homeassistant", "device_name") => s.device_name = v,
            ("game", "update_ms") => s.update_ms = v.parse().unwrap_or(100),
            ("game", "experimental") => s.experimental = v == "1",
            ("game", "notifications") => s.notifications = v != "0",
            ("game", "check_updates") => s.check_updates = v != "0",
            ("game", "debug_key") => {
                s.debug_key =
                    v.trim_start_matches(['F', 'f']).parse().ok().filter(|n| (1..=12).contains(n)).unwrap_or(8)
            }
            _ => {}
        }
    }
    Some(s)
}

fn ini_text(s: &Settings) -> String {
    let one_line = |v: &str| v.replace(['\r', '\n'], " ");
    format!(
        "; ViceHA settings, written by ViceHA Setup. Change them there, or here and then restart the game\r\n\
         ; (or press ViceHook's reload key, Insert).\r\n\
         [mqtt]\r\nhost={}\r\nport={}\r\nusername={}\r\npassword={}\r\n\r\n\
         [homeassistant]\r\ndiscovery_prefix={}\r\ntopic={}\r\ndevice_name={}\r\n\r\n\
         [game]\r\n; How often the game is read, in milliseconds (50 to 2000).\r\nupdate_ms={}\r\n\
         ; 1: also the siren and on-a-bike values (less well known game functions).\r\nexperimental={}\r\n\
         ; 0: no messages in the corner of the screen.\r\nnotifications={}\r\n\
         ; 1: once per game start, ask GitHub whether a newer ViceHA is out. Nothing is downloaded.\r\ncheck_updates={}\r\n\
         ; The key that opens the debug menu.\r\ndebug_key=F{}\r\n",
        one_line(&s.host),
        s.port,
        one_line(&s.username),
        one_line(&s.password),
        one_line(&s.discovery_prefix),
        one_line(&s.topic),
        one_line(&s.device_name),
        s.update_ms.clamp(50, 2000),
        s.experimental as u8,
        s.notifications as u8,
        s.check_updates as u8,
        s.debug_key
    )
}

/// yyyymmdd-hhmmss in UTC, for backup folder names.
fn stamp() -> String {
    let secs = std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).map(|d| d.as_secs()).unwrap_or(0);
    let (days, rem) = (secs / 86400, secs % 86400);
    // Civil date from days since 1970-01-01 (Howard Hinnant's algorithm).
    let z = days as i64 + 719468;
    let era = z.div_euclid(146097);
    let doe = z - era * 146097;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let y = yoe + era * 400 + if m <= 2 { 1 } else { 0 };
    format!("{y:04}{m:02}{d:02}-{:02}{:02}{:02}", rem / 3600, rem % 3600 / 60, rem % 60)
}

struct Backup {
    dir: PathBuf,
    made: bool,
}

impl Backup {
    fn new(mods: &Path) -> Self {
        Backup { dir: mods.join("ViceHA-backup").join(stamp()), made: false }
    }
    /// Moves `file` into the backup folder.
    fn take(&mut self, file: &Path, log: &mut Vec<String>) -> std::io::Result<()> {
        if !self.made {
            std::fs::create_dir_all(&self.dir)?;
            self.made = true;
        }
        let to = self.dir.join(file.file_name().unwrap_or_default());
        std::fs::rename(file, &to)?;
        log.push(format!(
            "Kept the old {} in {}",
            file.file_name().unwrap_or_default().to_string_lossy(),
            self.dir.display()
        ));
        Ok(())
    }
}

/// Writes `bytes` to `path`, moving a different file that is there to the backup first.
fn put(path: &Path, bytes: &[u8], backup: &mut Backup, log: &mut Vec<String>) -> Result<(), String> {
    let name = path.file_name().unwrap_or_default().to_string_lossy().to_string();
    if let Ok(old) = std::fs::read(path) {
        if old == bytes {
            log.push(format!("{name} is already up to date"));
            return Ok(());
        }
        backup
            .take(path, log)
            .map_err(|e| format!("Couldn't move the old {name} aside: {e}. Is the game still running?"))?;
    }
    std::fs::write(path, bytes).map_err(|e| format!("Couldn't write {name}: {e}"))?;
    log.push(format!("Installed {name}"));
    Ok(())
}

pub struct Plan<'a> {
    pub mods: &'a Path,
    pub settings: &'a Settings,
    pub install_vicehook: bool,
}

pub fn install(plan: &Plan) -> Result<Vec<String>, (String, Vec<String>)> {
    let mut log = Vec::new();
    let run = |log: &mut Vec<String>| -> Result<(), String> {
        std::fs::create_dir_all(plan.mods).map_err(|e| format!("Couldn't make {}: {e}", plan.mods.display()))?;
        let mut backup = Backup::new(plan.mods);
        if plan.install_vicehook {
            put(&plan.mods.join("ViceHook.dll"), VICEHOOK_DLL, &mut backup, log)?;
            put(&plan.mods.join("ViceHook-LICENSE.txt"), VICEHOOK_LICENSE, &mut backup, log)?;
        } else if plan.mods.join("ViceHook.dll").is_file() {
            log.push("Kept your ViceHook.dll".into());
        }
        put(&plan.mods.join("ViceHA.asi"), VICEHA_ASI, &mut backup, log)?;
        put(&plan.mods.join("ViceHA.manifest.ini"), manifest_text().as_bytes(), &mut backup, log)?;
        put(&plan.mods.join("ViceHA.ini"), ini_text(plan.settings).as_bytes(), &mut backup, log)?;
        Ok(())
    };
    match run(&mut log) {
        Ok(()) => Ok(log),
        Err(e) => Err((e, log)),
    }
}

/// Moves ViceHA (and ViceHook, if asked) out of the mods folder into the backup folder.
pub fn uninstall(mods: &Path, vicehook_too: bool) -> Result<Vec<String>, String> {
    let mut log = Vec::new();
    let mut backup = Backup::new(mods);
    let mut names = vec!["ViceHA.asi", "ViceHA.manifest.ini", "ViceHA.ini"];
    if vicehook_too {
        names.push("ViceHook.dll");
        names.push("ViceHook-LICENSE.txt");
    }
    for n in names {
        let p = mods.join(n);
        if p.is_file() {
            backup.take(&p, &mut log).map_err(|e| format!("Couldn't move {n}: {e}. Is the game still running?"))?;
        }
    }
    if log.is_empty() {
        log.push("ViceHA wasn't installed here".into());
    }
    Ok(log)
}

pub struct Status {
    pub viceha: Option<bool>, // Some(true): this version, Some(false): another version
    /// The installed ViceHA's version, when it says (0.3.1 and newer do).
    pub viceha_version: Option<String>,
    pub vicehook: Option<bool>,
    pub ini: bool,
}

pub fn status(mods: &Path) -> Status {
    let asi = std::fs::read(mods.join("ViceHA.asi")).ok();
    Status {
        viceha: asi.as_ref().map(|b| b == VICEHA_ASI),
        viceha_version: asi.as_deref().and_then(version_in),
        vicehook: std::fs::read(mods.join("ViceHook.dll")).ok().map(|b| b == VICEHOOK_DLL),
        ini: mods.join("ViceHA.ini").is_file(),
    }
}

/// The version ViceHA.asi carries as "ViceHA-version:x.y.z".
pub fn version_in(asi: &[u8]) -> Option<String> {
    const MARK: &[u8] = b"ViceHA-version:";
    let at = asi.windows(MARK.len()).position(|w| w == MARK)? + MARK.len();
    let v: String =
        asi[at..].iter().take(20).take_while(|b| b.is_ascii_digit() || **b == b'.').map(|b| *b as char).collect();
    (v.matches('.').count() == 2).then_some(v)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn install_update_and_uninstall_keep_backups() {
        let root = std::env::temp_dir().join(format!("viceha-test-{}", std::process::id()));
        let mods = root.join("mods");
        let _ = std::fs::remove_dir_all(&root);
        // Someone else's ViceHook is there already.
        std::fs::create_dir_all(&mods).unwrap();
        std::fs::write(mods.join("ViceHook.dll"), b"kerosene's vicehook").unwrap();
        let mut s = Settings { username: "game".into(), password: "pa=ss".into(), debug_key: 9, ..Default::default() };
        let log = install(&Plan { mods: &mods, settings: &s, install_vicehook: false }).unwrap();
        assert!(log.iter().any(|l| l.contains("Kept your ViceHook")));
        assert_eq!(std::fs::read(mods.join("ViceHook.dll")).unwrap(), b"kerosene's vicehook");
        assert_eq!(std::fs::read(mods.join("ViceHA.asi")).unwrap(), VICEHA_ASI);
        let manifest = std::fs::read_to_string(mods.join("ViceHA.manifest.ini")).unwrap();
        assert!(
            manifest.contains(&format!("version = {}\r\n", env!("CARGO_PKG_VERSION"))) && manifest.contains("[plugin]")
        );
        let back = read_settings(&mods).unwrap();
        assert_eq!(back, s, "the ini reads back as written");
        // Again with a changed setting and ViceHook replaced: the old files go to a backup.
        s.port = 1884;
        install(&Plan { mods: &mods, settings: &s, install_vicehook: true }).unwrap();
        assert_eq!(std::fs::read(mods.join("ViceHook.dll")).unwrap(), VICEHOOK_DLL);
        assert!(mods.join("ViceHook-LICENSE.txt").is_file());
        let backups: Vec<_> = std::fs::read_dir(mods.join("ViceHA-backup")).unwrap().flatten().collect();
        assert_eq!(backups.len(), 1);
        assert!(backups[0].path().join("ViceHook.dll").is_file());
        assert!(backups[0].path().join("ViceHA.ini").is_file());
        assert_eq!(read_settings(&mods).unwrap().port, 1884);
        let st = status(&mods);
        assert_eq!((st.viceha, st.vicehook, st.ini), (Some(true), Some(true), true));
        assert_eq!(st.viceha_version.as_deref(), Some(env!("CARGO_PKG_VERSION")), "the plugin says its version");
        // Uninstall moves ViceHA out, ViceHook stays.
        std::thread::sleep(std::time::Duration::from_millis(1100)); // a new backup folder name
        uninstall(&mods, false).unwrap();
        assert!(
            !mods.join("ViceHA.asi").exists()
                && !mods.join("ViceHA.ini").exists()
                && !mods.join("ViceHA.manifest.ini").exists()
        );
        assert!(mods.join("ViceHook.dll").is_file());
        let _ = std::fs::remove_dir_all(&root);
    }

    #[test]
    fn stamp_looks_right() {
        let s = stamp();
        assert_eq!(s.len(), 15);
        assert!(s.starts_with("20"));
    }
}

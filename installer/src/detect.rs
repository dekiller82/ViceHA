//! Finding the emulator and its mods folder.

use std::path::{Path, PathBuf};

#[derive(Clone, Copy, PartialEq, Eq, Debug)]
pub enum Kind {
    Vodka,
    Larp,
    MiniXs,
    Victory,
    Darner,
}

impl Kind {
    pub fn name(self) -> &'static str {
        match self {
            Kind::Vodka => "VODKA",
            Kind::Larp => "larp",
            Kind::MiniXs => "MiniXS",
            Kind::Victory => "VIctory",
            Kind::Darner => "darner",
        }
    }
}

/// The program files each emulator is started from.
pub const EXES: &[(&str, Kind)] = &[
    ("vodka.exe", Kind::Vodka),
    ("larp.exe", Kind::Larp),
    ("bandaid.exe", Kind::Larp),
    ("MiniXS.exe", Kind::MiniXs),
    ("victory.exe", Kind::Victory),
    ("foxhound.exe", Kind::Victory),
    ("OceanDrive.exe", Kind::Victory),
    ("darner.exe", Kind::Darner),
];

#[derive(Clone, Debug)]
pub struct Found {
    pub kind: Kind,
    pub exe: PathBuf,
    pub mods: PathBuf,
    /// Whether the emulator loads ViceHook from its mods folder by itself (None: unknown).
    pub loads_vicehook: Option<bool>,
}

fn local_app_data() -> PathBuf {
    std::env::var_os("LOCALAPPDATA").map(PathBuf::from).unwrap_or_default()
}

/// The mods folder ViceHook and its plugins go in, for this emulator.
fn mods_for(kind: Kind, exe: &Path) -> PathBuf {
    let dir = exe.parent().unwrap_or(Path::new("."));
    match kind {
        Kind::Vodka => dir.join("mods"),
        Kind::Larp => {
            // larp in a bin folder: the mods folder beside bin, if there is one.
            let is_bin = dir.file_name().is_some_and(|n| n.eq_ignore_ascii_case("bin"));
            match dir.parent() {
                Some(parent) if is_bin && parent.join("mods").is_dir() => parent.join("mods"),
                _ => dir.join("mods"),
            }
        }
        Kind::MiniXs => local_app_data().join("larp").join("mods"),
        Kind::Victory => local_app_data().join("victory").join("mods"),
        Kind::Darner => std::env::var_os("DARNER_HOME")
            .map(|h| PathBuf::from(h).join("mods"))
            .unwrap_or_else(|| local_app_data().join("darner").join("mods")),
    }
}

/// larp and its forks load the mods folder themselves only in builds that know ViceHook: those name
/// `ViceHook.dll` in their code. VODKA, VIctory and darner load every DLL in their mods folder.
fn loads_vicehook(kind: Kind, exe: &Path) -> Option<bool> {
    match kind {
        Kind::Vodka | Kind::Victory | Kind::Darner => Some(true),
        _ => {
            let bytes = std::fs::read(exe).ok()?;
            let needle = b"ViceHook.dll";
            let wide: Vec<u8> = needle.iter().flat_map(|&b| [b, 0]).collect();
            Some(contains(&bytes, needle) || contains(&bytes, &wide))
        }
    }
}

fn contains(hay: &[u8], needle: &[u8]) -> bool {
    hay.windows(needle.len()).any(|w| w == needle)
}

/// What a folder (or a program file) the user picked is.
pub fn inspect(picked: &Path) -> Option<Found> {
    let candidates: Vec<PathBuf> = if picked.is_file() {
        vec![picked.to_path_buf()]
    } else {
        let mut v = Vec::new();
        for sub in ["", "bin", "runtime"] {
            for (exe, _) in EXES {
                v.push(picked.join(sub).join(exe));
            }
        }
        v
    };
    for exe in candidates {
        let Some(name) = exe.file_name().and_then(|n| n.to_str()) else { continue };
        let Some(&(_, kind)) = EXES.iter().find(|(e, _)| e.eq_ignore_ascii_case(name)) else { continue };
        if !exe.is_file() {
            continue;
        }
        return Some(Found { kind, mods: mods_for(kind, &exe), loads_vicehook: loads_vicehook(kind, &exe), exe });
    }
    None
}

/// Looks for emulators: the usual places first, then every fixed drive a few folders deep.
pub fn search(progress: impl Fn(&str)) -> Vec<Found> {
    let mut out: Vec<Found> = Vec::new();
    let add = |f: Found, out: &mut Vec<Found>| {
        if !out.iter().any(|o| o.exe == f.exe) {
            out.push(f);
        }
    };
    for p in [local_app_data().join("VODKA"), local_app_data().join("larp"), local_app_data().join("victory")] {
        if let Some(f) = inspect(&p) {
            add(f, &mut out);
        }
    }
    for letter in b'C'..=b'Z' {
        let root = PathBuf::from(format!("{}:\\", letter as char));
        if !root.is_dir() {
            continue;
        }
        progress(&format!("Looking on {}:", letter as char));
        walk(&root, 0, &mut |exe, kind| {
            add(Found { kind, mods: mods_for(kind, exe), loads_vicehook: loads_vicehook(kind, exe), exe: exe.to_path_buf() }, &mut out)
        });
    }
    out
}

const SKIP: &[&str] = &[
    "windows", "program files", "program files (x86)", "programdata", "$recycle.bin", "system volume information",
    "node_modules", ".git", "target", "appdata", "msocache", "recovery", "steamapps", "perflogs",
];

fn walk(dir: &Path, depth: u32, found: &mut dyn FnMut(&Path, Kind)) {
    let Ok(entries) = std::fs::read_dir(dir) else { return };
    for e in entries.flatten() {
        let Ok(ft) = e.file_type() else { continue };
        let name = e.file_name();
        let name = name.to_string_lossy();
        if ft.is_file() {
            if let Some(&(_, kind)) = EXES.iter().find(|(x, _)| x.eq_ignore_ascii_case(&name)) {
                found(&e.path(), kind);
            }
        } else if ft.is_dir() && depth < 4 && !SKIP.iter().any(|s| s.eq_ignore_ascii_case(&name)) {
            walk(&e.path(), depth + 1, found);
        }
    }
}

/// Emulators running now (their files can't be replaced while they run).
pub fn running() -> Vec<String> {
    use windows_sys::Win32::Foundation::{CloseHandle, INVALID_HANDLE_VALUE};
    use windows_sys::Win32::System::Diagnostics::ToolHelp::{
        CreateToolhelp32Snapshot, PROCESSENTRY32W, Process32FirstW, Process32NextW, TH32CS_SNAPPROCESS,
    };
    let mut out = Vec::new();
    // SAFETY: plain Win32 calls with a zeroed, sized PROCESSENTRY32W.
    unsafe {
        let snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if snap == INVALID_HANDLE_VALUE {
            return out;
        }
        let mut e: PROCESSENTRY32W = std::mem::zeroed();
        e.dwSize = std::mem::size_of::<PROCESSENTRY32W>() as u32;
        let mut ok = Process32FirstW(snap, &mut e) != 0;
        while ok {
            let len = e.szExeFile.iter().position(|&c| c == 0).unwrap_or(e.szExeFile.len());
            let name = String::from_utf16_lossy(&e.szExeFile[..len]);
            if EXES.iter().any(|(x, _)| x.eq_ignore_ascii_case(&name)) && !out.contains(&name) {
                out.push(name);
            }
            ok = Process32NextW(snap, &mut e) != 0;
        }
        CloseHandle(snap);
    }
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn finds_vodka_and_larp_in_bin() {
        let root = std::env::temp_dir().join(format!("viceha-detect-{}", std::process::id()));
        let _ = std::fs::remove_dir_all(&root);
        std::fs::create_dir_all(root.join("vodka")).unwrap();
        std::fs::write(root.join("vodka").join("vodka.exe"), b"MZ ... ViceHook.dll ...").unwrap();
        let f = inspect(&root.join("vodka")).unwrap();
        assert_eq!(f.kind, Kind::Vodka);
        assert_eq!(f.mods, root.join("vodka").join("mods"));
        assert_eq!(f.loads_vicehook, Some(true));
        std::fs::create_dir_all(root.join("cnf").join("bin")).unwrap();
        std::fs::create_dir_all(root.join("cnf").join("mods")).unwrap();
        std::fs::write(root.join("cnf").join("bin").join("larp.exe"), b"MZ old").unwrap();
        let f = inspect(&root.join("cnf")).unwrap();
        assert_eq!(f.kind, Kind::Larp);
        assert_eq!(f.mods, root.join("cnf").join("mods"));
        assert_eq!(f.loads_vicehook, Some(false));
        assert!(inspect(&root).is_none());
        let _ = std::fs::remove_dir_all(&root);
    }
}

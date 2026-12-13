// The installer carries ViceHA.asi and ViceHook.dll inside it. They are built first by build-all.bat:
// ViceHA.asi from this repository (..\build), ViceHook.dll from ViceHook's own source (..\dist).
use std::path::PathBuf;

fn main() {
    let root = PathBuf::from(std::env::var("CARGO_MANIFEST_DIR").unwrap()).parent().unwrap().to_path_buf();
    let asi = root.join("build").join("ViceHA.asi");
    let dll = root.join("dist").join("ViceHook.dll");
    let ver = std::fs::read_to_string(root.join("dist").join("ViceHook.version")).unwrap_or_else(|_| "unknown".into());
    for (p, what) in [(&asi, "ViceHA.asi"), (&dll, "ViceHook.dll")] {
        if !p.is_file() {
            panic!("{what} is missing at {}: run build-all.bat in the repository's folder", p.display());
        }
        println!("cargo:rerun-if-changed={}", p.display());
    }
    println!("cargo:rerun-if-changed={}", root.join("dist").join("ViceHook.version").display());
    println!("cargo:rustc-env=VICEHA_ASI={}", asi.display());
    println!("cargo:rustc-env=VICEHOOK_DLL={}", dll.display());
    println!("cargo:rustc-env=VICEHOOK_VERSION={}", ver.trim());
}

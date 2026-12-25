use std::path::Path;

fn sources(dir: &Path, build: &mut cc::Build) {
    let mut paths: Vec<_> = dir.read_dir().unwrap().map(|e| e.unwrap().path()).collect();
    paths.sort();
    for path in paths {
        if path.is_dir() {
            sources(&path, build);
        } else if path.extension().and_then(|e| e.to_str()) == Some("c") {
            build.file(path);
        }
    }
}

fn main() {
    println!("cargo:rerun-if-changed=core");
    let mut c = cc::Build::new();
    c.include("core/core")
        .include("core")
        .include("core/gfx")
        .define("LEXBOR_STATIC", None)
        .flag("-include")
        .flag("core/offline-platform.h")
        .flag("-std=gnu11")
        .flag("-ffunction-sections")
        .flag("-fdata-sections")
        .warnings(false)
        .debug(false)
        .opt_level(1);
    if std::env::var("CARGO_CFG_TARGET_ARCH").unwrap() == "x86" {
        c.flag("-march=i486")
            .flag("-mno-sse")
            .flag("-mno-sse2")
            .flag("-mno-mmx")
            .flag("-mfpmath=387");
    }
    sources(Path::new("core"), &mut c);
    c.compile("lodestone");
    println!("cargo:rustc-link-lib=m");
}

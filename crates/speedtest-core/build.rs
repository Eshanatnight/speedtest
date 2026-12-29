use std::env;
use std::path::{Path, PathBuf};
use std::process::Command;

fn main() {
    let manifest_dir =
        PathBuf::from(env::var("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR set by cargo"));
    let repo_root = manifest_dir
        .ancestors()
        .nth(2)
        .expect("crates/speedtest-core sits two levels below repo root");

    println!(
        "cargo:rerun-if-changed={}",
        repo_root.join("CMakeLists.txt").display()
    );
    println!(
        "cargo:rerun-if-changed={}",
        repo_root.join("src/core").display()
    );
    println!(
        "cargo:rerun-if-changed={}",
        repo_root.join("src/ffi").display()
    );

    let mut cfg = cmake::Config::new(repo_root);
    cfg.define("SPEEDTEST_BUILD_CLI", "OFF")
        .define("SPEEDTEST_BUILD_FFI", "ON")
        .define("BUILD_TESTING", "OFF")
        .define("SPEEDTEST_WERROR", "ON")
        .build_target("speedtest_ffi");

    if env::var_os("CMAKE_CXX_COMPILER").is_none()
        && let Some((cc, cxx)) = detect_llvm_toolchain()
    {
        cfg.define("CMAKE_C_COMPILER", cc);
        cfg.define("CMAKE_CXX_COMPILER", cxx);
    }

    if env::var_os("FETCHCONTENT_SOURCE_DIR_CURL").is_none()
        && let Some(curl_src) = find_cached_curl_src(repo_root)
    {
        cfg.define("FETCHCONTENT_SOURCE_DIR_CURL", curl_src);
    }

    // Use a separate build subdir inside OUT_DIR for cmake's build artifacts.
    let dst = cfg.build();
    let build_dir = dst.join("build");
    let build_dir = if build_dir.exists() { build_dir } else { dst };

    println!("cargo:rustc-link-search=native={}", build_dir.display());
    let curl_lib_dir = build_dir.join("_deps/curl-build/lib");
    if curl_lib_dir.exists() {
        println!("cargo:rustc-link-search=native={}", curl_lib_dir.display());
    }
    // Single-config generators vs multi-config generators (MSVC).
    for subdir in ["Release", "Debug", "RelWithDebInfo", "MinSizeRel"] {
        let p = build_dir.join(subdir);
        if p.exists() {
            println!("cargo:rustc-link-search=native={}", p.display());
        }
        let cp = curl_lib_dir.join(subdir);
        if cp.exists() {
            println!("cargo:rustc-link-search=native={}", cp.display());
        }
    }

    println!("cargo:rustc-link-lib=static=speedtest_ffi");
    println!("cargo:rustc-link-lib=static=speedtest_network");
    println!("cargo:rustc-link-lib=static=speedtest_core");
    let curl_lib_name = detect_curl_lib_name(&curl_lib_dir);
    println!("cargo:rustc-link-lib=static={curl_lib_name}");

    let target_os = env::var("CARGO_CFG_TARGET_OS").unwrap_or_default();
    match target_os.as_str() {
        "macos" => {
            println!("cargo:rustc-link-lib=dylib=c++");
            println!("cargo:rustc-link-lib=dylib=z");
            println!("cargo:rustc-link-lib=dylib=ldap");
            println!("cargo:rustc-link-lib=dylib=lber");
            println!("cargo:rustc-link-lib=framework=SystemConfiguration");
            println!("cargo:rustc-link-lib=framework=CoreFoundation");
            println!("cargo:rustc-link-lib=framework=CoreServices");
            link_openssl(&build_dir);
        }
        "linux" => {
            println!("cargo:rustc-link-lib=dylib=stdc++");
            println!("cargo:rustc-link-lib=dylib=z");
            println!("cargo:rustc-link-lib=dylib=pthread");
            println!("cargo:rustc-link-lib=dylib=dl");
            link_openssl(&build_dir);
        }
        "windows" => {
            for lib in [
                "crypt32", "ws2_32", "advapi32", "secur32", "bcrypt", "ncrypt",
            ] {
                println!("cargo:rustc-link-lib=dylib={lib}");
            }
        }
        _ => {}
    }
}

fn detect_curl_lib_name(curl_lib_dir: &Path) -> &'static str {
    let candidates = [
        ("libcurl-d.a", "curl-d"),
        ("curl-d.lib", "curl-d"),
        ("libcurl.a", "curl"),
        ("curl.lib", "curl"),
    ];
    for dir in [
        curl_lib_dir.to_path_buf(),
        curl_lib_dir.join("Debug"),
        curl_lib_dir.join("Release"),
        curl_lib_dir.join("RelWithDebInfo"),
    ] {
        for (file, name) in candidates {
            if dir.join(file).is_file() {
                return name;
            }
        }
    }
    "curl"
}

fn find_cached_curl_src(repo_root: &Path) -> Option<PathBuf> {
    for preset in ["release", "debug"] {
        let candidate = repo_root.join("build").join(preset).join("_deps/curl-src");
        if candidate.is_dir() {
            return Some(candidate);
        }
    }
    None
}

fn detect_llvm_toolchain() -> Option<(PathBuf, PathBuf)> {
    let llvm_bin = Path::new("/opt/homebrew/opt/llvm/bin");
    let cc = llvm_bin.join("clang");
    let cxx = llvm_bin.join("clang++");
    if cc.is_file() && cxx.is_file() {
        return Some((cc, cxx));
    }
    None
}

fn link_openssl(build_dir: &Path) {
    if let Some(lib_dir) = openssl_lib_dir_from_cache(build_dir) {
        println!("cargo:rustc-link-search=native={}", lib_dir.display());
    } else if let Ok(root) = env::var("OPENSSL_ROOT_DIR") {
        let lib = PathBuf::from(root).join("lib");
        if lib.is_dir() {
            println!("cargo:rustc-link-search=native={}", lib.display());
        }
    } else if let Ok(output) = Command::new("brew").args(["--prefix", "openssl"]).output()
        && output.status.success()
    {
        let prefix = String::from_utf8_lossy(&output.stdout).trim().to_owned();
        let lib = PathBuf::from(prefix).join("lib");
        if lib.is_dir() {
            println!("cargo:rustc-link-search=native={}", lib.display());
        }
    }
    println!("cargo:rustc-link-lib=dylib=ssl");
    println!("cargo:rustc-link-lib=dylib=crypto");
}

fn openssl_lib_dir_from_cache(build_dir: &Path) -> Option<PathBuf> {
    let cache = std::fs::read_to_string(build_dir.join("CMakeCache.txt")).ok()?;
    for line in cache.lines() {
        if let Some(rest) = line.strip_prefix("OPENSSL_CRYPTO_LIBRARY:FILEPATH=") {
            return Path::new(rest).parent().map(Path::to_path_buf);
        }
    }
    None
}

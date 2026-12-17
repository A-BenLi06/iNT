// SPDX-License-Identifier: GPL-3.0-only
fn main() {
    let libs = std::env::current_dir().unwrap().join("out/lib");
    println!("cargo:rustc-link-search=native={}", libs.display());
    for name in ["wsm_dynarmic_bridge", "dynarmic", "fmt", "mcl", "Zydis", "Zycore"] {
        println!("cargo:rerun-if-changed=out/lib/{name}.lib");
        println!("cargo:rustc-link-lib=static={name}");
    }
    println!("cargo:rustc-link-lib=dylib=msvcprt");
}

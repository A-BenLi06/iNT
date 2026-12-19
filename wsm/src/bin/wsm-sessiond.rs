#[cfg(all(windows, target_arch = "x86_64"))]
fn main() -> std::io::Result<()> {
    wsm::session::serve()
}

#[cfg(not(all(windows, target_arch = "x86_64")))]
fn main() {
    eprintln!("wsm-sessiond requires Windows x86_64");
    std::process::exit(1);
}

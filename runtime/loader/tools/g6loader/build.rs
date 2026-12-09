//! Puts assets/icon.ico into the exe, so Explorer, the taskbar and shortcuts show it.

fn main() {
    println!("cargo:rerun-if-changed=assets/icon.ico");
    println!("cargo:rerun-if-changed=build.rs");
    if std::env::var("CARGO_CFG_TARGET_OS").as_deref() == Ok("windows") {
        let mut res = winresource::WindowsResource::new();
        res.set_icon("assets/icon.ico");
        res.set("ProductName", "8Ball");
        res.set("FileDescription", "8Ball mod loader");
        if let Err(e) = res.compile() {
            panic!("could not compile the icon resource: {e}");
        }
    }
}

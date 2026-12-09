//! The tree view recurses once per nesting level of the file (the reader allows 256 levels), and each level is a
//! few nested egui closures. The default 1 MiB main-thread stack of a Windows exe is too small for that bound.

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    if std::env::var("CARGO_CFG_TARGET_ENV").as_deref() == Ok("msvc") {
        println!("cargo:rustc-link-arg-bins=/STACK:33554432");
    }
}

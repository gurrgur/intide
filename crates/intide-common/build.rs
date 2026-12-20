// Install paths are compiled in (see paths.rs): rebuild when they change.
fn main() {
    println!("cargo:rerun-if-env-changed=INTIDE_INSTALLED_DATA_DIR");
    println!("cargo:rerun-if-env-changed=INTIDE_INSTALLED_LIBEXEC_DIR");
}

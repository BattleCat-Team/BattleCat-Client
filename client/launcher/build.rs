fn main() {
    // tauri-build embeds the icons but only watches its config.
    println!("cargo:rerun-if-changed=icons");
    tauri_build::build()
}

//! Exercise the real wrapper, never the session locker or PAM.
use std::{fs, os::unix::fs::symlink, process::Command};

#[test]
fn lock_background_follows_desktop() {
    let tmp = tempfile::tempdir().unwrap();
    let dir = tmp.path();
    symlink("/usr/bin/echo", dir.join("gtklock")).unwrap();
    fs::create_dir(dir.join("intide")).unwrap();
    fs::write(dir.join("photo.jpg"), []).unwrap();
    let check = |solid: bool, expect_photo: bool| {
        let data = format!(
            r#"{{"appearance":{{"wallpaper_solid":{solid},"wallpaper":"~/photo.jpg"}}}}"#
        );
        fs::write(dir.join("intide/shell.json"), data).unwrap();
        let out = Command::new(env!("CARGO_BIN_EXE_intide-lock"))
            .arg("-p")
            .env("PATH", dir)
            .env("HOME", dir)
            .env("XDG_CONFIG_HOME", dir)
            .env("XDG_RUNTIME_DIR", dir)
            .output()
            .unwrap();
        assert!(out.status.success());
        let css = fs::read_to_string(dir.join("intide-lock/style.css")).unwrap();
        assert_eq!(css.contains("photo.jpg"), expect_photo);
    };
    check(false, true);
    check(true, false);
}

//! Exercise the real wrapper, never the session locker or PAM.
use std::{fs, os::unix::fs::symlink, process::Command};

#[test]
fn lock_background_follows_desktop_without_flashing_the_old_photo() {
    let tmp = tempfile::tempdir().unwrap();
    let dir = tmp.path();
    symlink("/usr/bin/echo", dir.join("gtklock")).unwrap();
    let module = dir.join("libintide_lock_tides.so");
    fs::write(&module, []).unwrap();
    fs::create_dir(dir.join("intide")).unwrap();
    fs::write(dir.join("photo.jpg"), []).unwrap();
    let check = |mode: &str, solid: bool, expect_module: bool, expect_photo: bool| {
        let data = format!(
            r#"{{"appearance":{{"tides":"{mode}","wallpaper_solid":{solid},"wallpaper":"~/photo.jpg"}}}}"#
        );
        fs::write(dir.join("intide/shell.json"), data).unwrap();
        let out = Command::new(env!("CARGO_BIN_EXE_intide-lock"))
            .arg("-p")
            .env("PATH", dir)
            .env("HOME", dir)
            .env("XDG_CONFIG_HOME", dir)
            .env("XDG_RUNTIME_DIR", dir)
            .env("INTIDE_LIBEXEC_DIR", dir)
            .output()
            .unwrap();
        assert!(out.status.success());
        let args = String::from_utf8(out.stdout).unwrap();
        assert_eq!(args.contains("--gtk-module="), expect_module);
        let css = fs::read_to_string(dir.join("intide-lock/style.css")).unwrap();
        assert_eq!(css.contains("photo.jpg"), expect_photo);
    };
    check("lowrise", false, true, false);
    check("lunation", true, true, false);
    check("off", false, false, true);
    check("off", true, false, false);
    fs::remove_file(module).unwrap();
    check("lowrise", false, false, false);
}

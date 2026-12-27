//! Which picture the desktop and the lock screen show.

use std::path::PathBuf;

use crate::config::Config;
use crate::paths;

/// The default wallpaper has one picture for light and one for dark mode.
pub fn default_picture(dark: bool) -> PathBuf {
    paths::data_path(if dark { "backgrounds/intide-dark.jpg" } else { "backgrounds/intide-light.jpg" })
}

/// `None` for a solid color. The picture may be missing: show the color then.
pub fn picture(config: &Config, dark: bool) -> Option<PathBuf> {
    if config.bool("appearance.wallpaper_solid") {
        return None;
    }
    let path = config.string("appearance.wallpaper");
    Some(match path.strip_prefix('~') {
        _ if path.is_empty() => default_picture(dark),
        Some(rest) => PathBuf::from(format!("{}{rest}", paths::home().display())),
        None => PathBuf::from(path),
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn default_follows_the_mode_and_a_chosen_picture_does_not() {
        let dir = tempfile::tempdir().unwrap();
        let config = Config::new(dir.path().join("shell.json"));
        for dark in [false, true] {
            assert_eq!(picture(&config, dark), Some(default_picture(dark)));
            assert!(default_picture(dark).is_file());
        }
        config.set("appearance.wallpaper", "/a.jpg");
        assert_eq!(picture(&config, true), Some("/a.jpg".into()));
        config.set("appearance.wallpaper", "~/a.jpg");
        assert_eq!(picture(&config, true), Some(paths::home().join("a.jpg")));
        config.set("appearance.wallpaper_solid", true);
        assert_eq!(picture(&config, true), None);
    }
}

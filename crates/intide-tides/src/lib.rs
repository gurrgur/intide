//! Native Tides rendering core, independent of any toolkit.

mod location;
mod scene;
mod sky;

pub use location::coordinates;
pub use scene::{Color, Mode, Scene};

use intide_common::config::Config;
use std::time::Duration;

pub fn mode(config: &Config) -> Option<Mode> {
    match config.string("appearance.tides").as_str() {
        "lunation" => Some(Mode::Lunation),
        "lowrise" => Some(Mode::Lowrise),
        _ => None,
    }
}

pub fn cadence(disabled: bool, battery: bool, percent: f64, saver: bool) -> Duration {
    if disabled || saver || battery && percent <= 20. {
        Duration::from_secs(60)
    } else if battery {
        Duration::from_millis(250)
    } else {
        Duration::from_millis(65)
    }
}

pub fn dimensions(width: f64, height: f64, scale: f64) -> (i32, i32) {
    // Bound pixel storage on high-DPI and ultra-wide outputs.
    let scale = scale.min((4_000_000. / (width * height)).sqrt());
    let w = (width * scale).round().max(1.) as i32;
    let h = (height * scale).round().max(1.) as i32;
    (w, h)
}

/// CPU only; call from a worker thread.
pub fn render(
    width: i32,
    height: i32,
    mode: Mode,
    at: i64,
    coordinates: (f64, f64),
) -> Result<(Scene, cairo::ImageSurfaceDataOwned), cairo::Error> {
    let sky = sky::at(at as f64, coordinates.0, coordinates.1);
    let scene = Scene::new(width, height, mode, sky);
    let pixels = scene.paint()?;
    Ok((scene, pixels))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn conserve_power() {
        let ac = cadence(false, false, 0., false);
        let battery = cadence(false, true, 70., false);
        let still = cadence(true, false, 0., false);
        assert!(ac < battery && battery < still);
        assert_eq!(cadence(false, true, 20., false), still);
        assert_eq!(cadence(false, false, 90., true), still);
    }
}

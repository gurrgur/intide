//! Solstice's click-only Dip, in the 24 px coordinates of design/intide/solstice-tides.html.

use adw::prelude::*;
use gtk::cairo;
use std::f64::consts::{PI, TAU};

const DURATION_MS: u32 = 800;
const DIP_MS: f64 = 150.0;

pub(super) fn icon(button: &gtk::Button) -> gtk::DrawingArea {
    let area = gtk::DrawingArea::builder()
        .content_width(24)
        .content_height(24)
        .build();
    let weak = area.downgrade();
    let target = adw::CallbackAnimationTarget::new(move |_| {
        if let Some(area) = weak.upgrade() {
            area.queue_draw();
        }
    });
    // Adwaita skips to the resting frame when GTK animations are disabled.
    let animation = adw::TimedAnimation::new(&area, 0.0, DURATION_MS.into(), DURATION_MS, target);
    animation.set_easing(adw::Easing::Linear);
    let dip = animation.clone();
    button.connect_clicked(move |_| {
        if dip.widget().is_mapped() && dip.state() != adw::AnimationState::Playing {
            dip.play();
        }
    });
    area.set_draw_func(move |area, cr, width, height| {
        cr.translate(f64::from(width - 24) / 2.0, f64::from(height - 24) / 2.0);
        cr.set_source_color(&area.color());
        // With motion off, hold the low point only while the button is pressed.
        let pressed = !area.settings().is_gtk_enable_animations()
            && area
                .parent()
                .is_some_and(|p| p.state_flags().contains(gtk::StateFlags::ACTIVE));
        let _ = draw(cr, if pressed { DIP_MS } else { animation.value() });
    });
    area
}

fn sun_offset(ms: f64) -> f64 {
    if ms >= DURATION_MS.into() {
        return 0.0;
    }
    if ms < DIP_MS {
        return 2.65 * (1.0 - (PI * ms / DIP_MS).cos()) / 2.0;
    }
    let t = (ms - DIP_MS) / 49.0;
    2.65 * (-0.4 * t).exp() * (t.cos() + 0.4 * t.sin())
}

fn pulse(ms: f64) -> f64 {
    let bell = |t: f64| (PI * t.clamp(0.0, 1.0)).sin().powi(2);
    bell(ms / 240.0) - 0.35 * bell((ms - 220.0) / 235.0)
}

fn draw(cr: &cairo::Context, ms: f64) -> Result<(), cairo::Error> {
    cr.set_line_cap(cairo::LineCap::Round);
    // Each reflection expands from its center, with the lower band trailing by 70 ms.
    for (y, width, half, spread) in [
        (16.0, 2.4, 8.51, 0.95 * pulse(ms - 45.0)),
        (20.1, 2.2, 4.77, 1.55 * pulse(ms - 115.0)),
    ] {
        cr.set_line_width(width);
        cr.move_to(12.0 - half - spread, y);
        cr.line_to(12.0 + half + spread, y);
        cr.stroke()?;
    }
    cr.rectangle(0.0, 0.0, 24.0, 12.8);
    cr.clip();
    cr.arc(12.0, 12.0 + sun_offset(ms), 9.4, 0.0, TAU);
    cr.fill()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn frame(ms: f64) -> Vec<u8> {
        let mut surface = cairo::ImageSurface::create(cairo::Format::A8, 24, 24).unwrap();
        draw(&cairo::Context::new(&surface).unwrap(), ms).unwrap();
        surface.data().unwrap().to_vec()
    }

    #[test]
    fn dip_reaches_both_reflections_in_order_then_returns_to_rest() {
        let rest = frame(0.0);
        assert_eq!(sun_offset(DIP_MS), 2.65);
        assert!(sun_offset(300.0) < 0.0);
        assert!(frame(DIP_MS)[13 * 24..14 * 24].iter().all(|&a| a == 0));
        let early = frame(100.0);
        let lower = 18 * 24;
        assert_ne!(&early[..13 * 24], &rest[..13 * 24]);
        assert_ne!(&early[14 * 24..lower], &rest[14 * 24..lower]);
        assert_eq!(&early[lower..], &rest[lower..]);
        assert_ne!(&frame(235.0)[lower..], &rest[lower..]);
        assert_eq!(frame(DURATION_MS.into()), rest);
    }
}

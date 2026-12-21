//! The coast and sky are painted off the GTK thread. Only the small, moving
//! highlights are rebuilt by the frame clock; no screen-sized pixel uploads per tick.

use super::sky::Sky;
use cairo::{
    Context, Format, ImageSurface, ImageSurfaceDataOwned, LinearGradient, Operator, RadialGradient,
};
use std::f64::consts::{FRAC_PI_2, PI, TAU};

#[derive(Clone, Copy, PartialEq)]
pub enum Mode {
    Lunation,
    Lowrise,
}

#[derive(Clone, Copy, Debug)]
pub struct Color(pub f64, pub f64, pub f64);

impl Color {
    fn hex(n: u32) -> Self {
        let component = |n: u32| f64::from(n & 255) / 255.;
        Self(component(n >> 16), component(n >> 8), component(n))
    }

    fn mix(self, b: Self, t: f64) -> Self {
        Self(
            self.0 + t * (b.0 - self.0),
            self.1 + t * (b.1 - self.1),
            self.2 + t * (b.2 - self.2),
        )
    }

    fn source(self, c: &Context, alpha: f64) {
        c.set_source_rgba(self.0, self.1, self.2, alpha);
    }
}

fn smooth(a: f64, b: f64, x: f64) -> f64 {
    let t = ((x - a) / (b - a)).clamp(0., 1.);
    t * t * (3. - 2. * t)
}

struct Random(u64);
impl Random {
    fn next(&mut self) -> f64 {
        self.0 = self.0 * 16807 % 2147483647;
        self.0 as f64 / 2147483647.
    }
}

fn gradient(c: &Context, y: f64, end: f64, stops: &[(f64, Color)]) -> Result<(), cairo::Error> {
    let g = LinearGradient::new(0., y, 0., end);
    for &(pos, rgb) in stops {
        g.add_color_stop_rgb(pos, rgb.0, rgb.1, rgb.2);
    }
    c.set_source(g)
}

fn glow(
    c: &Context,
    x: f64,
    y: f64,
    radius: f64,
    color: Color,
    alpha: f64,
) -> Result<(), cairo::Error> {
    let g = RadialGradient::new(x, y, 0., x, y, radius);
    for (pos, opacity) in [(0., 1.), (0.38, 0.39), (1., 0.)] {
        g.add_color_stop_rgba(pos, color.0, color.1, color.2, opacity * alpha);
    }
    c.set_source(g)?;
    c.rectangle(x - radius, y - radius, 2. * radius, 2. * radius);
    c.fill()
}

const HORIZON: f64 = 0.535;

struct Disc {
    x: f64,
    y: f64,
    r: f64,
    light: f64,
    angle: f64,
    lit_right: bool,
}

impl Disc {
    fn project(mode: Mode, sky: Sky, warm: f64, w: f64, h: f64) -> Self {
        let horizon = (h * HORIZON).round();
        // Match design/intide/loading.html and the Lunation/Lowrise spinner arcs:
        // warm daylight rests on the horizon as the full Solstice dome; twilight
        // smoothly raises, tilts and phases it into tonight's real lunar phase.
        let light = sky.illumination + warm * (1. - sky.illumination);
        let lift = (1. - light) * if mode == Mode::Lowrise { 0.45 } else { 1. };
        let r = (h * 0.192).min(w * 0.26) * (1. - 0.29 * lift);
        Self {
            x: w / 2.,
            y: horizon - r * 0.085 - h * 0.17 * lift,
            r,
            light,
            angle: -0.48 * lift,
            lit_right: sky.lit_right,
        }
    }

    fn shift(&self) -> f64 {
        2. * (self.light * (1. - self.light)).max(0.).sqrt()
    }

    fn paint(&self, c: &Context, w: f64, h: f64, warm: f64) -> Result<(), cairo::Error> {
        let horizon = (h * HORIZON).round();
        let r = self.r;
        let shift = self.shift();
        c.save()?;
        c.rectangle(0., 0., w, horizon);
        c.clip();
        c.translate(self.x, self.y);
        c.rotate(self.angle);
        if self.lit_right {
            c.scale(-1., 1.);
        }
        c.set_operator(Operator::Screen);
        if warm < 1. {
            glow(c, 0., 0., r * 2.7, Color::hex(0x88baff), 0.25 * (1. - warm))?;
        }
        if warm > 0. {
            glow(
                c,
                -r * 0.25 * shift,
                0.,
                r * 2.4,
                Color::hex(0xffb25f),
                0.8 * warm,
            )?;
            glow(c, 0., 0., r * 1.42, Color::hex(0xffe297), 0.75 * warm)?;
        }
        c.set_operator(Operator::Over);
        if self.light < 1. - 1e-4 {
            c.arc(0., 0., r, 0., TAU);
            gradient(
                c,
                -r,
                r,
                &[(0., Color::hex(0x192e58)), (1., Color::hex(0x4976a1))],
            )?;
            c.fill_preserve()?;
            let rim = smooth(1., 0.96, self.light);
            if rim > 0. {
                Color::hex(0xc9efff).source(c, rim / 3.);
                c.set_line_width(h / 900.);
                c.stroke()?;
            } else {
                c.new_path();
            }
        }
        if self.light > 1e-4 {
            // Left limb (mirrored when right-lit) followed by the projected elliptical terminator.
            c.arc_negative(0., 0., r, -FRAC_PI_2, FRAC_PI_2);
            let width = 2. * self.light - 1.;
            if width.abs() > 1e-6 {
                c.save()?;
                c.scale(width.abs(), 1.);
                if width > 0. {
                    c.arc_negative(0., 0., r, FRAC_PI_2, -FRAC_PI_2);
                } else {
                    c.arc(0., 0., r, FRAC_PI_2, 3. * FRAC_PI_2);
                }
                c.restore()?;
            }
            c.close_path();
            let base = Color::hex(0xc0f2ff).mix(Color::hex(0xffbd54), warm);
            gradient(c, -r, r, &[(0., Color::hex(0xfffdf3)), (1., base)])?;
            c.fill()?;
        }
        c.restore()
    }
}

pub struct Scene {
    pub width: i32,
    pub height: i32,
    warm: f64,
    disc: Disc,
}

impl Scene {
    pub(crate) fn new(width: i32, height: i32, mode: Mode, sky: Sky) -> Self {
        let warm = smooth(-12., 0., sky.sun_altitude);
        Self {
            width,
            height,
            warm,
            disc: Disc::project(mode, sky, warm, width as f64, height as f64),
        }
    }

    fn tint(&self, night: u32, day: u32) -> Color {
        Color::hex(night).mix(Color::hex(day), self.warm)
    }

    pub(crate) fn paint(&self) -> Result<ImageSurfaceDataOwned, cairo::Error> {
        let canvas = ImageSurface::create(Format::ARgb32, self.width, self.height)?;
        let c = Context::new(&canvas)?;
        let (w, h) = (self.width as f64, self.height as f64);
        let horizon = (h * HORIZON).round();
        // The two twilight palettes from design/intide/loading.html.
        let edge = self.tint(0x97dfd5, 0xffd598);
        gradient(
            &c,
            0.,
            horizon,
            &[
                (0., self.tint(0x060c20, 0x101932)),
                (0.38, self.tint(0x102451, 0x37385f)),
                (0.7, self.tint(0x235984, 0x965575)),
                (0.91, self.tint(0x54a9b5, 0xff9365)),
                (1., edge),
            ],
        )?;
        c.paint()?;
        gradient(
            &c,
            horizon,
            h,
            &[
                (0., self.tint(0x296581, 0xb86a65)),
                (0.28, self.tint(0x122446, 0x482f4c)),
                (0.73, Color::hex(0x101831)),
                (1., Color::hex(0x070e1f)),
            ],
        )?;
        c.rectangle(0., horizon, w, h - horizon);
        c.fill()?;
        glow(
            &c,
            w / 2.,
            horizon,
            h * 0.68,
            self.tint(0x337ed9, 0xff9255),
            0.52,
        )?;
        c.save()?;
        c.scale(1., 0.24);
        glow(&c, w / 2., horizon / 0.24, h * 0.69, edge, 0.8)?;
        c.restore()?;
        let mut rng = Random(31);
        let stars = 0.98 - 0.62 * self.warm;
        for _ in 0..(w * h / 1850.) as usize {
            let x = rng.next() * w;
            let y = rng.next() * horizon;
            let r = (0.3 + 1.15 * rng.next().powi(5)) * h / 900.;
            Color::hex(0xe9faff).source(&c, (1. - y / horizon) * stars);
            c.arc(x, y, r, 0., TAU);
            c.fill()?;
        }
        // Stable headlands and their foreshortened reflections, back to front.
        let mut rng = Random(23);
        let span = w.min((w * 0.5 - (h * 0.192).min(w * 0.26)) / 0.42);
        let ridges = [
            ([0.38, 0.36, 0.065, 0.09], self.tint(0x30507b, 0x884e69)),
            ([0.30, 0.31, 0.14, 0.12], self.tint(0x20365f, 0x513a5a)),
            ([0.255, 0.19, 0.11, 0.21], self.tint(0x13264c, 0x282845)),
            ([0.13, 0.14, 0.065, 0.108], self.tint(0x0a1732, 0x141c36)),
        ];
        for (ridge, ink) in ridges {
            let fill = LinearGradient::new(0., horizon - h * 0.2, 0., horizon);
            fill.add_color_stop_rgb(0., ink.0, ink.1, ink.2);
            fill.add_color_stop_rgba(1., ink.0, ink.1, ink.2, 0.74);
            for side in 0..2 {
                let sign = if side == 0 { 1. } else { -1. };
                let peak = ridge[side + 2] * h.min(w);
                let phase = rng.next() * TAU;
                c.move_to(side as f64 * w, horizon);
                for i in 0..=600 {
                    let u = i as f64 / 600.;
                    let mut ridge_height = 1. + 0.21 * (9. * u + phase).sin();
                    let mut f: f64 = 1.;
                    while f < 100. {
                        ridge_height += 0.16 * ((24. * u + phase) * f).sin() / f.powf(0.8);
                        f *= 2.15;
                    }
                    c.line_to(
                        side as f64 * w + sign * span * ridge[side] * u,
                        horizon - peak * ridge_height * (1. - u).powf(0.9),
                    );
                }
                c.close_path();
                let path = c.copy_path()?;
                c.set_source(&fill)?;
                c.fill()?;
                c.save()?;
                c.translate(0., horizon * 1.72);
                c.scale(1., -0.72);
                c.append_path(&path);
                c.clip();
                c.set_source(&fill)?;
                c.paint_with_alpha(0.55)?;
                c.restore()?;
            }
        }
        self.disc.paint(&c, w, h, self.warm)?;
        // Fixed, fine grain prevents gradient bands without flicker between frames.
        let noise: Vec<u8> = (0..128 * 128)
            .flat_map(|_| {
                let grey = (rng.next() * 255.) as u32;
                (0xff000000 | (grey * 0x010101)).to_ne_bytes()
            })
            .collect();
        let tile = ImageSurface::create_for_data(noise, Format::ARgb32, 128, 128, 512)?;
        let pattern = cairo::SurfacePattern::create(&tile);
        pattern.set_extend(cairo::Extend::Repeat);
        c.set_source(pattern)?;
        c.paint_with_alpha(0.055)?;
        drop(c);
        // All drawing contexts have been released, so the pixels are exclusively owned.
        Ok(canvas.take_data().expect("private wallpaper surface"))
    }

    pub fn effects(&self, t: f64, mut stroke: impl FnMut(f64, f64, f64, f64, Color, f64)) {
        let w = self.width as f64;
        let h = self.height as f64;
        let horizon = (h * HORIZON).round();
        let unit = h / 900.;
        let mut rng = Random(719);
        let water = self.tint(0x86e4fc, 0xffcb8d);
        for _ in 0..320 {
            let v = rng.next().powi(2);
            let sway = (t + rng.next() * TAU).sin();
            let size = rng.next();
            stroke(
                w * rng.next() + unit * 8. * sway,
                horizon + v * (h - horizon),
                unit * (4. + 90. * v) * size,
                unit * (0.6 + 2. * v),
                water,
                (0.035 + 0.075 * size) * (1. - v).powi(2) * (1. + 0.4 * sway),
            );
        }
        let disc = &self.disc;
        let sign = if disc.lit_right { 1. } else { -1. };
        let x = disc.x + sign * disc.r * 0.49 * disc.shift();
        let reflection = self.tint(0xa0edff, 0xffed9d);
        for i in 0..128 {
            let n = i as f64;
            let u = n / 128.;
            let drift = (17. * n + t).sin() + 0.55 * (6.7 * n - 1.4 * t).sin();
            let half =
                disc.r * (1. - 0.82 * u) * (0.68 + 0.28 * (7.9 * n + t * 0.8).sin() + 0.12 * drift);
            let alpha = (1. - u).powf(1.65) * (0.62 + 0.28 * (23. * n - t).sin());
            stroke(
                x + disc.r * (0.035 + 0.31 * u) * drift - half,
                horizon + 1. + u * u * (h - horizon) * 0.84,
                2. * half,
                (0.7 + 2. * u) * unit,
                reflection,
                alpha * (0.28 + 0.72 * disc.light),
            );
        }
        let stars = 1. - self.warm;
        if stars > 0. {
            let white = Color::hex(0xe2f6ff);
            for _ in 0..60 {
                let x = rng.next() * w;
                let y = rng.next() * h * 0.32;
                let twinkle = 0.34 + 0.26 * (t * (0.55 + rng.next()) + x).sin();
                if (disc.x - x).hypot(disc.y - y) > disc.r {
                    stroke(x, y, unit * 1.5, unit * 1.5, white, twinkle * stars);
                }
            }
            // Short, infrequent meteors, not a repeating particle shower.
            let age = t.rem_euclid(653.);
            if age < 0.95 {
                let origin = 0.48 + 0.26 * (t / 653.).floor().sin();
                for i in 0..35 {
                    let f = i as f64 / 35.;
                    let advance = age - 0.31 * f;
                    stroke(
                        w * (origin - 0.16 * advance),
                        h * (0.06 + 0.13 * advance),
                        w * 0.0016,
                        unit,
                        white,
                        (age * PI / 0.95).sin() * (1. - f) * stars,
                    );
                }
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const NIGHT: Sky = Sky {
        sun_altitude: -25.,
        illumination: 0.5,
        lit_right: false,
    };

    #[test]
    fn centered_loading_screen_arcs() {
        let horizon = (800. * HORIZON).round();
        let disc = |mode, warm| Disc::project(mode, NIGHT, warm, 1200., 800.);
        let high = disc(Mode::Lunation, 0.);
        let low = disc(Mode::Lowrise, 0.);
        assert_eq!((high.x, low.x), (600., 600.));
        let lift = |d: &Disc| horizon - d.y - d.r * 0.085;
        assert!((lift(&low) / lift(&high) - 0.45).abs() < 1e-6);
        assert!((high.angle - -0.24).abs() < 1e-6);
        assert!((low.angle - -0.108).abs() < 1e-6);
        assert_eq!(high.light, NIGHT.illumination);
        // Daylight sun rests cleanly on the horizon as the full Solstice dome.
        let sun = disc(Mode::Lunation, 1.);
        assert_eq!(sun.light, 1.);
        assert_eq!(sun.angle, 0.);
        assert!(lift(&sun).abs() < 1e-6);
        // Twilight smoothly interpolates phase and elevation between day and night.
        let dusk = disc(Mode::Lunation, 0.5);
        assert!((dusk.light - 0.75).abs() < 1e-6);
        assert!((lift(&dusk) / lift(&high) - 0.5).abs() < 1e-6);
    }

    #[test]
    fn warm_days_and_blue_nights_in_both_modes() {
        for mode in [Mode::Lunation, Mode::Lowrise] {
            let scene = |sun_altitude| {
                Scene::new(
                    320,
                    180,
                    mode,
                    Sky {
                        sun_altitude,
                        ..NIGHT
                    },
                )
            };
            let noon = scene(70.);
            assert_eq!(noon.warm, 1.);
            assert_eq!(noon.disc.light, 1.);
            assert_eq!(noon.disc.angle, 0.);
            assert_eq!(scene(-6.).warm, 0.5);
            assert_eq!(scene(-18.).warm, 0.);
        }
    }

    #[test]
    fn full_new_and_sided_phases_render_distinct_opaque_frames() {
        let render = |illumination, lit_right| {
            Scene::new(
                320,
                180,
                Mode::Lunation,
                Sky {
                    illumination,
                    lit_right,
                    ..NIGHT
                },
            )
            .paint()
            .unwrap()
        };
        let luma = |data: &ImageSurfaceDataOwned, x: usize, y: usize| {
            let i = 4 * (y * 320 + x);
            assert_eq!(data[i + 3], 255);
            u32::from(data[i]) + u32::from(data[i + 1]) + u32::from(data[i + 2])
        };
        let full = render(1., false);
        let new = render(0., false);
        assert!(luma(&full, 160, 72) > luma(&new, 160, 72));
        assert_eq!(&*full, &*render(1., true));
        // Quarter moon flips cleanly between left-lit (waning) and right-lit (waxing).
        let left = render(0.5, false);
        let right = render(0.5, true);
        assert!(luma(&left, 146, 78) > luma(&left, 174, 78));
        assert!(luma(&right, 174, 78) > luma(&right, 146, 78));
        // Near-new and near-full phases render cleanly without path or rim artifacts.
        for illumination in [0.0001, 0.97] {
            let pixels = render(illumination, true);
            assert_eq!(pixels[3], 255);
        }
    }

    #[test]
    fn reflection_tracks_lit_side_and_centers_at_full_and_new() {
        let centroid = |illumination, lit_right| {
            let scene = Scene::new(
                320,
                180,
                Mode::Lunation,
                Sky {
                    illumination,
                    lit_right,
                    ..NIGHT
                },
            );
            let mut sum = 0.;
            let mut count = 0.;
            let mut i = 0;
            scene.effects(201., |x, _, w, _, _, _| {
                if (320..448).contains(&i) {
                    sum += x + w / 2.;
                    count += 1.;
                }
                i += 1;
            });
            sum / count
        };
        let full = centroid(1., false);
        let new = centroid(0., true);
        let left = centroid(0.5, false);
        let right = centroid(0.5, true);
        assert!((full - new).abs() < 3.);
        assert!(left < full - 8.);
        assert!(right > full + 8.);
    }
}

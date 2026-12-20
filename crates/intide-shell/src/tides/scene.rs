//! The coast and sky are painted off the GTK thread. Only the small, moving
//! highlights are rebuilt by the frame clock; no screen-sized pixel uploads per tick.

use super::sky::Sky;
use gtk::cairo::{
    Context, Format, ImageSurface, ImageSurfaceDataOwned, LinearGradient, Operator, RadialGradient,
};
use gtk::gdk;
use gtk::graphene::Rect;
use gtk::prelude::*;
use std::f64::consts::{FRAC_PI_2, PI, TAU};

#[derive(Clone, Copy, PartialEq)]
pub(super) enum Mode {
    Lunation,
    Lowrise,
}

#[derive(Clone, Copy, Debug)]
struct Color(f64, f64, f64);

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

    fn rgba(self, alpha: f64) -> gdk::RGBA {
        gdk::RGBA::new(
            self.0 as f32,
            self.1 as f32,
            self.2 as f32,
            alpha.clamp(0., 1.) as f32,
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

fn gradient(
    c: &Context,
    y: f64,
    end: f64,
    stops: &[(f64, Color)],
) -> Result<(), gtk::cairo::Error> {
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
) -> Result<(), gtk::cairo::Error> {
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
    opacity: f64,
    light: f64,
    angle: f64,
    lunar: bool,
}

impl Disc {
    fn project(mode: Mode, sky: Sky, w: f64, h: f64) -> Self {
        let lunar = sky.sun_altitude < -0.27;
        let altitude = if lunar {
            sky.moon_altitude
        } else {
            sky.sun_altitude
        };
        // The loading scenes' two arcs, driven by elevation instead of a loop.
        let lift =
            altitude.to_radians().sin().max(0.) * if mode == Mode::Lowrise { 0.45 } else { 1. };
        let r = (h * 0.192).min(w * 0.26) * (1. - 0.29 * lift);
        let mut opacity = smooth(-0.27, 0.05, altitude);
        if lunar {
            opacity *= 1. - smooth(-6., -0.27, sky.sun_altitude);
        }
        Self {
            x: w / 2.,
            y: h * (HORIZON - 0.17 * lift) - r * 0.085,
            r,
            opacity,
            lunar,
            light: if lunar { sky.illumination } else { 1. },
            angle: if lunar { sky.limb_angle } else { 0. },
        }
    }

    fn paint(&self, c: &Context, w: f64, h: f64) -> Result<(), gtk::cairo::Error> {
        if self.opacity <= 0. {
            return Ok(());
        }
        let r = self.r;
        c.save()?;
        c.rectangle(0., 0., w, HORIZON * h);
        c.clip();
        c.translate(self.x, self.y);
        c.set_operator(Operator::Screen);
        let base = if self.lunar {
            glow(
                c,
                0.,
                0.,
                r * 2.7,
                Color::hex(0x88baff),
                0.25 * self.opacity,
            )?;
            Color::hex(0xc0f2ff)
        } else {
            glow(
                c,
                -r * 0.25,
                0.,
                r * 2.4,
                Color::hex(0xffb25f),
                0.8 * self.opacity,
            )?;
            glow(
                c,
                0.,
                0.,
                r * 1.42,
                Color::hex(0xffe297),
                0.75 * self.opacity,
            )?;
            Color::hex(0xffbd54)
        };
        c.set_operator(Operator::Over);
        c.rotate(self.angle);
        c.arc(0., 0., r, 0., TAU);
        if self.lunar {
            c.save()?;
            c.clip_preserve();
            gradient(
                c,
                -r,
                r,
                &[(0., Color::hex(0x192e58)), (1., Color::hex(0x4976a1))],
            )?;
            c.paint_with_alpha(self.opacity)?;
            c.restore()?;
            Color::hex(0xc9efff).source(c, self.opacity / 3.);
            c.set_line_width(h / 900.);
            c.stroke()?;
            // Right limb followed by the projected, elliptical terminator.
            c.arc(0., 0., r, -FRAC_PI_2, FRAC_PI_2);
            let width = 1. - 2. * self.light;
            if width.abs() > 1e-6 {
                c.save()?;
                c.scale(width, 1.);
                c.arc_negative(0., 0., r, FRAC_PI_2, -FRAC_PI_2);
                c.restore()?;
            }
            c.close_path();
        }
        c.clip();
        gradient(c, -r, r, &[(0., Color::hex(0xfffdf3)), (1., base)])?;
        c.paint_with_alpha(self.opacity)?;
        c.restore()
    }
}

pub(super) struct Scene {
    pub width: i32,
    pub height: i32,
    warm: f64,
    disc: Disc,
}

impl Scene {
    pub fn new(width: i32, height: i32, mode: Mode, sky: Sky) -> Self {
        Self {
            width,
            height,
            warm: smooth(-12., 0., sky.sun_altitude),
            disc: Disc::project(mode, sky, width as f64, height as f64),
        }
    }

    fn tint(&self, night: u32, day: u32) -> Color {
        Color::hex(night).mix(Color::hex(day), self.warm)
    }

    pub fn paint(&self) -> Result<ImageSurfaceDataOwned, gtk::cairo::Error> {
        let canvas = ImageSurface::create(Format::ARgb32, self.width, self.height)?;
        let c = Context::new(&canvas)?;
        let (w, h) = (self.width as f64, self.height as f64);
        let horizon = h * HORIZON;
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
        self.disc.paint(&c, w, h)?;
        // Fixed, fine grain prevents gradient bands without flicker between frames.
        let noise: Vec<u8> = (0..128 * 128)
            .flat_map(|_| {
                let grey = (rng.next() * 255.) as u32;
                (0xff000000 | (grey * 0x010101)).to_ne_bytes()
            })
            .collect();
        let tile = ImageSurface::create_for_data(noise, Format::ARgb32, 128, 128, 512)?;
        let pattern = gtk::cairo::SurfacePattern::create(&tile);
        pattern.set_extend(gtk::cairo::Extend::Repeat);
        c.set_source(pattern)?;
        c.paint_with_alpha(0.055)?;
        drop(c);
        // All drawing contexts have been released, so the pixels are exclusively owned.
        Ok(canvas.take_data().expect("private wallpaper surface"))
    }

    pub fn effects(&self, snapshot: &gtk::Snapshot, t: f64) {
        let w = self.width as f64;
        let h = self.height as f64;
        let horizon = h * HORIZON;
        let unit = h / 900.;
        let stroke = |x: f64, y: f64, len: f64, height: f64, color: Color, opacity: f64| {
            snapshot.append_color(
                &color.rgba(opacity),
                &Rect::new(x as f32, y as f32, len as f32, height as f32),
            );
        };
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
        if disc.opacity > 0. {
            let x = disc.x + disc.angle.cos() * disc.r * (1. - disc.light) * 0.55;
            let reflection = self.tint(0xa0edff, 0xffed9d);
            for i in 0..128 {
                let n = i as f64;
                let u = n / 128.;
                let drift = (17. * n + t).sin() + 0.55 * (6.7 * n - 1.4 * t).sin();
                let half = disc.r
                    * (1. - 0.82 * u)
                    * (0.68 + 0.28 * (7.9 * n + t * 0.8).sin() + 0.12 * drift);
                let alpha = (1. - u).powf(1.65) * (0.62 + 0.28 * (23. * n - t).sin());
                stroke(
                    x + disc.r * (0.035 + 0.31 * u) * drift - half,
                    horizon + 1. + u * u * (h - horizon) * 0.84,
                    2. * half,
                    (0.7 + 2. * u) * unit,
                    reflection,
                    alpha * disc.opacity * (0.28 + 0.72 * disc.light),
                );
            }
        }
        let stars = 1. - self.warm;
        if stars > 0. {
            let white = Color::hex(0xe2f6ff);
            for _ in 0..60 {
                let x = rng.next() * w;
                let y = rng.next() * h * 0.32;
                let twinkle = 0.34 + 0.26 * (t * (0.55 + rng.next()) + x).sin();
                if disc.opacity == 0. || (disc.x - x).hypot(disc.y - y) > disc.r {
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
        moon_altitude: 45.,
        illumination: 0.5,
        limb_angle: -0.5,
    };

    #[test]
    fn centered_loading_screen_arcs() {
        let disc = |mode| Disc::project(mode, NIGHT, 1200., 800.);
        let high = disc(Mode::Lunation);
        let low = disc(Mode::Lowrise);
        assert_eq!((high.x, low.x), (600., 600.));
        let lift = |d: &Disc| 800. * HORIZON - d.y - d.r * 0.085;
        assert!((lift(&low) / lift(&high) - 0.45).abs() < 1e-6);
        assert_eq!(high.angle, NIGHT.limb_angle);
        assert_eq!(high.light, NIGHT.illumination);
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
            assert!(!noon.disc.lunar);
            assert_eq!(scene(-6.).warm, 0.5);
            assert_eq!(scene(-18.).warm, 0.);
        }
    }

    #[test]
    fn full_and_new_moon_render_different_opaque_frames() {
        let render = |illumination| {
            Scene::new(
                320,
                180,
                Mode::Lunation,
                Sky {
                    illumination,
                    ..NIGHT
                },
            )
            .paint()
            .unwrap()
        };
        let full = render(1.);
        let new = render(0.);
        let index = 4 * (72 * 320 + 160);
        let pixel = |data: &ImageSurfaceDataOwned| {
            u32::from_ne_bytes(data[index..index + 4].try_into().unwrap())
        };
        assert_eq!(pixel(&new) >> 24, 255);
        assert!(pixel(&full) > pixel(&new));
        assert_eq!(&*full, &*render(1.));
    }
}

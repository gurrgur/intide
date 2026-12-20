//! The coast and sky are painted off the GTK thread. Only the small, moving
//! highlights are rebuilt by the frame clock; no screen-sized pixel uploads per tick.

use super::sky::{Body, Sky};
use super::weather::Weather;
use gtk::cairo::{
    Context, Format, ImageSurface, ImageSurfaceDataOwned, LinearGradient, RadialGradient,
};
use gtk::graphene::{Point, Rect};
use gtk::prelude::*;
use gtk::{gdk, gsk};
use std::f64::consts::{FRAC_PI_2, PI, TAU};

#[derive(Clone, Copy, PartialEq)]
pub(super) enum Mode {
    Lunation,
    Lowrise,
    Almanac,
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

// Zenith, upper sky, lower sky, horizon, reflected sky, deep water, headlands.
// Elevation, not clock hour: civil and nautical twilight stretch with the seasons.
fn palette(alt: f64, cloudy: bool) -> [Color; 7] {
    const STOPS: [(f64, [u32; 7]); 6] = [
        (
            -18.,
            [
                0x050b20, 0x102451, 0x235984, 0x89d7d1, 0x255977, 0x070e1f, 0x0a1732,
            ],
        ),
        (
            -9.,
            [
                0x0b1638, 0x203b78, 0x536eab, 0xb7bddb, 0x475f93, 0x0b142d, 0x121e41,
            ],
        ),
        (
            -4.,
            [
                0x141935, 0x40396c, 0x996792, 0xffac87, 0x955c7c, 0x101530, 0x1f2043,
            ],
        ),
        (
            1.,
            [
                0x101932, 0x37385f, 0x965575, 0xffbf7c, 0xb86a65, 0x080f22, 0x141c36,
            ],
        ),
        (
            9.,
            [
                0x1a3352, 0x547497, 0xe29d88, 0xffe6ae, 0xc9947e, 0x10233e, 0x182b45,
            ],
        ),
        (
            40.,
            [
                0x0c3458, 0x286a90, 0x69adc0, 0xd5eee2, 0x43899a, 0x0a243b, 0x0e3046,
            ],
        ),
    ];
    let i = STOPS
        .partition_point(|(h, _)| *h < alt)
        .clamp(1, STOPS.len() - 1);
    let (a, lo) = STOPS[i - 1];
    let (b, hi) = STOPS[i];
    std::array::from_fn(|j| {
        let rgb = Color::hex(lo[j]).mix(Color::hex(hi[j]), smooth(a, b, alt));
        if cloudy {
            let grey = (rgb.0 + 2. * rgb.1 + rgb.2) * 0.19;
            rgb.mix(Color(grey * 0.83, grey * 0.94, grey), 0.73)
        } else {
            rgb
        }
    })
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

#[derive(Clone, Copy)]
struct Disc {
    x: f64,
    y: f64,
    r: f64,
    opacity: f64,
    light: f64,
    angle: f64,
    color: Color,
    lunar: bool,
}

impl Disc {
    fn project(mode: Mode, sky: Sky, lunar: bool, w: f64, h: f64) -> Self {
        let Body { altitude, azimuth } = if lunar { sky.moon } else { sky.sun };
        let (x, y, r) = if mode == Mode::Almanac {
            // Equirectangular panorama: east at 1/4, south at 1/2, north at the seam.
            (
                w * azimuth / 360.,
                h * (HORIZON - altitude / 180.),
                h.min(w) * 0.045,
            )
        } else {
            let lift =
                altitude.to_radians().sin().max(0.) * if mode == Mode::Lowrise { 0.45 } else { 1. };
            let r = (h * 0.19).min(w * 0.26) * (1. - 0.29 * lift);
            (w / 2., h * (HORIZON - 0.32 * lift), r)
        };
        // Centred compositions reserve the Moon for dusk and night. Almanac
        // also shows a daytime Moon, at its own coordinates.
        let mut opacity = smooth(-0.27, 0.05, altitude);
        if lunar {
            let daylight = smooth(-6., 0., sky.sun.altitude);
            opacity *= 1. - daylight * if mode == Mode::Almanac { 0.72 } else { 1. };
        }
        Self {
            x,
            y,
            r,
            opacity,
            lunar,
            light: if lunar { sky.illumination } else { 1. },
            angle: if lunar { sky.limb_angle } else { 0. },
            color: if lunar {
                Color::hex(0xbdeafb)
            } else {
                Color::hex(0xffc475).mix(Color::hex(0xfffce0), smooth(0., 23., altitude))
            },
        }
    }

    fn paint(self, c: &Context, w: f64, h: f64) -> Result<(), gtk::cairo::Error> {
        if self.opacity <= 0. {
            return Ok(());
        }
        let (x, y, r) = (self.x, self.y, self.r);
        c.save()?;
        c.rectangle(0., 0., w, HORIZON * h);
        c.clip();
        glow(
            c,
            x,
            y,
            3. * r,
            self.color,
            self.opacity * (0.08 + 0.36 * self.light),
        )?;
        glow(
            c,
            x,
            y,
            1.42 * r,
            self.color,
            0.53 * self.opacity * self.light,
        )?;
        c.translate(x, y);
        c.rotate(self.angle);
        c.arc(0., 0., r, 0., TAU);
        if self.lunar {
            Color::hex(0x152950).source(c, 0.42 * self.opacity);
            c.fill_preserve()?;
            self.color.source(c, 0.27 * self.opacity);
            c.set_line_width((h / 900.).max(0.65));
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
        gradient(c, -r, r, &[(0., Color::hex(0xfffdf3)), (1., self.color)])?;
        c.paint_with_alpha(self.opacity)?;
        c.restore()
    }
}

pub(super) struct Scene {
    pub width: i32,
    pub height: i32,
    colors: [Color; 7],
    stars: f64,
    weather: Weather,
    discs: Vec<Disc>,
}

impl Scene {
    pub fn new(width: i32, height: i32, mode: Mode, sky: Sky, weather: Weather) -> Self {
        let w = width as f64;
        let h = height as f64;
        let cloudy = weather != Weather::Clear;
        let mut discs = Vec::new();
        for lunar in [false, true] {
            let mut disc = Disc::project(mode, sky, lunar, w, h);
            if cloudy {
                disc.opacity *= 0.38;
            }
            discs.push(disc);
            if mode == Mode::Almanac && disc.x.min(w - disc.x) < disc.r * 3. {
                disc.x += if disc.x < w / 2. { w } else { -w };
                discs.push(disc);
            }
        }
        Self {
            width,
            height,
            colors: palette(sky.sun.altitude, cloudy),
            stars: (1. - smooth(-16., -2., sky.sun.altitude)) * if cloudy { 0.08 } else { 1. },
            weather,
            discs,
        }
    }

    fn star_visible(&self, x: f64, y: f64) -> bool {
        !self
            .discs
            .iter()
            .any(|d| d.opacity > 0. && (d.x - x).hypot(d.y - y) < d.r)
    }

    pub fn paint(&self) -> Result<ImageSurfaceDataOwned, gtk::cairo::Error> {
        let canvas = ImageSurface::create(Format::ARgb32, self.width, self.height)?;
        let c = Context::new(&canvas)?;
        let (w, h) = (self.width as f64, self.height as f64);
        let horizon = h * HORIZON;
        let [top, sky, low, edge, water, deep, land] = self.colors;
        gradient(
            &c,
            0.,
            horizon,
            &[(0., top), (0.38, sky), (0.7, low), (1., edge)],
        )?;
        c.paint()?;
        gradient(
            &c,
            horizon,
            h,
            &[
                (0., water),
                (0.28, water.mix(deep, 0.6)),
                (0.8, deep),
                (1., deep.mix(Color::hex(0), 0.38)),
            ],
        )?;
        c.rectangle(0., horizon, w, h - horizon);
        c.fill()?;
        glow(&c, w / 2., horizon, h * 0.7, edge, 0.24)?;
        c.save()?;
        c.scale(1., 0.24);
        glow(&c, w / 2., horizon / 0.24, h * 0.69, edge, 0.55)?;
        c.restore()?;
        let mut rng = Random(31);
        for _ in 0..(w * h / 1900.) as usize {
            let x = rng.next() * w;
            let y = rng.next() * horizon;
            let r = (0.3 + 1.15 * rng.next().powi(5)) * h / 900.;
            if self.stars == 0. || !self.star_visible(x, y) {
                continue;
            }
            Color::hex(0xe9faff).source(&c, (1. - y / horizon) * self.stars);
            c.arc(x, y, r, 0., TAU);
            c.fill()?;
        }
        for disc in &self.discs {
            glow(
                &c,
                disc.x,
                horizon,
                h * 0.35,
                disc.color,
                0.35 * disc.light * disc.opacity,
            )?;
            disc.paint(&c, w, h)?;
        }
        // Stable headlands and their foreshortened reflections, back to front.
        let mut rng = Random(23);
        let span = w.min((w * 0.5 - (h * 0.192).min(w * 0.26)) / 0.42);
        let ridges = [
            [0.38, 0.36, 0.065, 0.09],
            [0.30, 0.31, 0.14, 0.12],
            [0.255, 0.19, 0.11, 0.21],
            [0.13, 0.14, 0.065, 0.108],
        ];
        for (layer, ridge) in ridges.into_iter().enumerate() {
            let haze = [0.46, 0.27, 0.12, 0.][layer];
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
                land.mix(edge, haze).source(&c, 0.92);
                c.fill()?;
                c.save()?;
                c.translate(0., horizon * 1.72);
                c.scale(1., -0.72);
                c.append_path(&path);
                land.mix(water, haze).source(&c, 0.75);
                c.fill()?;
                c.restore()?;
            }
        }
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
        c.paint_with_alpha(0.042)?;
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
        // Mist between ridges and high, slower veils of cloud.
        let cloudy = self.weather != Weather::Clear;
        let mut rng = Random(719);
        for i in 0..if cloudy { 36 } else { 18 } {
            let mist = i < 8;
            let x = w * (rng.next() + 0.08 * (t * 0.023 + i as f64 * 7.).sin());
            let y = horizon
                * if mist {
                    0.88 + rng.next() * 0.12
                } else {
                    0.12 + rng.next() * 0.73
                };
            let rx = w * (0.11 + 0.28 * rng.next());
            let ry = h * (0.013 + 0.033 * rng.next()) * if !mist && cloudy { 2.8 } else { 1. };
            let opacity = if mist {
                0.135
            } else if cloudy {
                0.22
            } else {
                0.048
            };
            let color = self.colors[3];
            snapshot.append_radial_gradient(
                &Rect::new(
                    (x - rx) as f32,
                    (y - ry) as f32,
                    (rx * 2.) as f32,
                    (ry * 2.) as f32,
                ),
                &Point::new(x as f32, y as f32),
                rx as f32,
                ry as f32,
                0.,
                1.,
                &[
                    gsk::ColorStop::new(0., color.rgba(opacity)),
                    gsk::ColorStop::new(1., color.rgba(0.)),
                ],
            );
        }
        for disc in &self.discs {
            if disc.opacity <= 0. {
                continue;
            }
            let x = disc.x + disc.angle.cos() * disc.r * (1. - disc.light) * 0.55;
            for i in 0..106 {
                let n = i as f64;
                let u = n / 106.;
                let drift = (17. * n + t).sin() + 0.55 * (6.7 * n - 1.4 * t).sin();
                let half = disc.r
                    * (1. - 0.82 * u)
                    * (0.68 + 0.28 * (7.9 * n + t * 0.8).sin() + 0.12 * drift);
                let alpha = (1. - u).powf(1.65) * (0.67 + 0.28 * (23. * n - t).sin());
                stroke(
                    x + disc.r * (0.035 + 0.31 * u) * drift - half,
                    horizon + 1. + u * u * h * 0.39,
                    2. * half,
                    (0.7 + 2. * u) * unit,
                    disc.color.mix(Color::hex(0xffffff), 0.48),
                    alpha * disc.opacity * (0.12 + 0.88 * disc.light),
                );
            }
        }
        for _ in 0..220 {
            let v = rng.next().powi(2);
            let sway = (t + rng.next() * TAU).sin();
            stroke(
                w * rng.next() + unit * 12. * sway,
                horizon + v * (h - horizon),
                unit * (5. + 90. * v) * rng.next(),
                unit * (0.7 + v),
                self.colors[3],
                0.09 * (1. - v).powi(2) * (1. + 0.5 * sway),
            );
        }
        let white = Color::hex(0xe2f6ff);
        if self.stars > 0.1 && !cloudy {
            for _ in 0..60 {
                let x = rng.next() * w;
                let y = rng.next() * h * 0.32;
                let twinkle = 0.34 + 0.26 * (t * (0.55 + rng.next()) + x).sin();
                if self.star_visible(x, y) {
                    stroke(x, y, unit * 1.5, unit * 1.5, white, twinkle * self.stars);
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
                        (age * PI / 0.95).sin() * (1. - f) * self.stars,
                    );
                }
            }
        }
        if matches!(self.weather, Weather::Rain | Weather::Snow) {
            let snow = self.weather == Weather::Snow;
            for _ in 0..260 {
                let size = 0.5 + rng.next();
                let y = (rng.next() + t * size * if snow { 0.046 } else { 0.32 }).fract();
                let x = (rng.next() + if snow { 0.01 * (t + y * 5.).sin() } else { 0. }) * w;
                let d = if snow { 2.4 } else { 0.8 };
                stroke(
                    x,
                    h * y,
                    d * unit * size,
                    unit * size * if snow { d } else { 12. },
                    white,
                    if snow { 0.44 } else { 0.22 },
                );
            }
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    const NIGHT: Sky = Sky {
        sun: Body {
            altitude: -25.,
            azimuth: 300.,
        },
        moon: Body {
            altitude: 45.,
            azimuth: 90.,
        },
        illumination: 0.5,
        limb_angle: -0.5,
    };

    #[test]
    fn sky_projections() {
        let disc = |mode| Disc::project(mode, NIGHT, true, 1200., 800.);
        let high = disc(Mode::Lunation);
        let low = disc(Mode::Lowrise);
        assert_eq!((high.x, low.x), (600., 600.));
        let horizon = 800. * HORIZON;
        assert!(((horizon - low.y) / (horizon - high.y) - 0.45).abs() < 1e-6);
        let east = disc(Mode::Almanac);
        assert_eq!(east.x, 300.);
        assert!((east.y - (horizon - 200.)).abs() < 1e-6);
        assert_eq!(east.angle, NIGHT.limb_angle);
        assert_eq!(east.light, NIGHT.illumination);
        assert_eq!(
            Disc::project(Mode::Lunation, NIGHT, false, 1200., 800.).opacity,
            0.
        );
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
                Weather::Clear,
            )
            .paint()
            .unwrap()
        };
        let full = render(1.);
        let new = render(0.);
        let index = 4 * (55 * 320 + 160);
        let pixel = |data: &ImageSurfaceDataOwned| {
            u32::from_ne_bytes(data[index..index + 4].try_into().unwrap())
        };
        assert_eq!(pixel(&new) >> 24, 255);
        assert!(pixel(&full) > pixel(&new));
        assert_eq!(&*full, &*render(1.));
    }
}

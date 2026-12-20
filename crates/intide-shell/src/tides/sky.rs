#[derive(Debug, Clone, Copy)]
pub(crate) struct Sky {
    pub sun: Body,
    pub moon: Body,
    pub illumination: f64,
    /// Radians toward the Sun on a horizon-level screen (right = 0, down = π/2).
    pub limb_angle: f64,
}

#[derive(Debug, Clone, Copy)]
pub(crate) struct Body {
    /// Apparent center, degrees above the horizon.
    pub altitude: f64,
    /// Degrees clockwise from north; longitude selects the meridian at a pole.
    pub azimuth: f64,
}

fn apparent(altitude: f64, azimuth: f64) -> Body {
    // Sæmundsson, standard atmosphere. Fade below -1° rather than extrapolate.
    let h = altitude.to_degrees();
    let a = h.max(-1.0);
    let correction = 1.02 / (60.0 * (a + 10.3 / (a + 5.11)).to_radians().tan());
    Body {
        altitude: h + correction.max(0.0) * (h + 2.0).clamp(0.0, 1.0),
        azimuth: azimuth.to_degrees().rem_euclid(360.0) % 360.0,
    }
}

/// UTC Unix seconds, geodetic degrees north and east, sea level.
pub(crate) fn at(unix_seconds: f64, latitude: f64, longitude: f64) -> Sky {
    // Days from J2000. Approximate modern TT−UTC for orbital motion only.
    let ut = unix_seconds / 86400.0 - 10957.5;
    let t = ut + 69.0 / 86400.0;
    let angle = |base: f64, rate: f64| (base + rate * t).to_radians();
    let (se, ce) = angle(23.43929, -0.0000003563).sin_cos();
    let (st, ct) = (280.460618 + 360.985647366 * ut + longitude)
        .to_radians()
        .sin_cos();
    let (sp, cp) = latitude.to_radians().sin_cos();

    // Ecliptic → equatorial → local east/north/up. Subtract observer before
    // measuring angles: lunar horizontal parallax can exceed a degree.
    let horizontal = |lon: f64, lat: f64, km: f64| {
        let (sl, cl) = lon.sin_cos();
        let (sb, cb) = lat.sin_cos();
        let x = km * cb * cl;
        let y = km * (cb * sl * ce - sb * se);
        let z = km * (cb * sl * se + sb * ce);
        let east = y * ct - x * st;
        let meridian = x * ct + y * st;
        let north = z * cp - meridian * sp;
        let up = z * sp + meridian * cp - 6371.0;
        let flat = east.hypot(north);
        (up.atan2(flat), east.atan2(north), up.hypot(flat))
    };

    // Meeus, Astronomical Algorithms, ch. 25 & 47, leading periodic terms.
    let m = angle(357.5291, 0.98560028); // solar anomaly
    let sun_lon = angle(280.46646, 0.98564736)
        + (1.9146 * m.sin() + 0.0200 * (2.0 * m).sin() - 0.00569).to_radians();
    let sun_km = 149597871.0 * (1.00014 - 0.01671 * m.cos() - 0.00014 * (2.0 * m).cos());
    let (sh, sa, sr) = horizontal(sun_lon, 0.0, sun_km);

    let l = angle(218.31645, 13.17639648);
    let d = angle(297.85019, 12.19074912); // mean elongation
    let p = angle(134.96340, 13.06499295); // lunar anomaly
    let f = angle(93.27210, 13.22935024); // argument of latitude
    let e = 2.0 * d - p;
    let lon = 6.289 * p.sin() + 1.274 * e.sin() + 0.658 * (2.0 * d).sin() + 0.214 * (2.0 * p).sin()
        - 0.185 * m.sin()
        - 0.114 * (2.0 * f).sin()
        + 0.059 * (e - p).sin()
        + 0.057 * (e - m).sin()
        + 0.053 * (2.0 * d + p).sin()
        + 0.046 * (2.0 * d - m).sin()
        + 0.041 * (p - m).sin()
        - 0.035 * d.sin()
        - 0.030 * (m + p).sin()
        + 0.015 * (2.0 * (d - f)).sin();
    let lat = 5.128 * f.sin()
        + 0.280 * (p + f).sin()
        + 0.277 * (p - f).sin()
        + 0.173 * (2.0 * d - f).sin()
        + 0.055 * (e + f).sin()
        + 0.046 * (e - f).sin()
        + 0.033 * (2.0 * d + f).sin()
        + 0.017 * (2.0 * p + f).sin();
    let km = 385001.0
        - 20905.0 * p.cos()
        - 3699.0 * e.cos()
        - 2956.0 * (2.0 * d).cos()
        - 570.0 * (2.0 * p).cos();
    let (mh, ma, mr) = horizontal(l + lon.to_radians(), lat.to_radians(), km);

    // Project the Sun onto the Moon's local tangent plane. Horizontal axes
    // already include parallactic rotation; use unrefracted rays for phase.
    let (ss, cs) = sh.sin_cos();
    let (sm, cm) = mh.sin_cos();
    let (sd, cd) = (sa - ma).sin_cos();
    let right = cs * sd;
    let down = sm * cs * cd - cm * ss;
    let toward_observer = mr / sr - (sm * ss + cm * cs * cd);
    let phase_cos = toward_observer / toward_observer.hypot(right.hypot(down));
    Sky {
        sun: apparent(sh, sa),
        moon: apparent(mh, ma),
        illumination: (1.0 + phase_cos) / 2.0,
        limb_angle: down.atan2(right),
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn close(actual: f64, expected: f64, tolerance: f64) {
        assert!(
            (actual - expected).abs() < tolerance,
            "{actual} vs {expected}"
        );
    }

    // JPL Horizons, topocentric airless az/el and illuminated fraction.
    // Limb bearings from the reference great-circle directions, y down.
    #[test]
    fn greenwich_2024_jan_01_midnight() {
        let s = at(1704067200.0, 51.48, 0.0);
        close(s.sun.azimuth, 358.5125, 0.03);
        close(s.sun.altitude, -61.5734, 0.03);
        close(s.moon.azimuth, 107.1099, 0.1);
        close(s.moon.altitude, 28.1752 + 0.031, 0.1);
        close(s.illumination, 0.77551, 0.001);
        close(s.limb_angle, 2.1410, 0.005);
    }

    #[test]
    fn sydney_2024_jan_18_0900_utc() {
        let s = at(1705568400.0, -33.87, 151.21);
        close(s.sun.azimuth, 245.4492, 0.03);
        close(s.moon.azimuth, 339.6963, 0.1);
        close(s.moon.altitude, 40.5837 + 0.020, 0.1);
        close(s.illumination, 0.52527, 0.001);
        close(s.limb_angle, -3.0837, 0.005);
    }

    #[test]
    fn svalbard_2024_jun_21_noon_utc() {
        let s = at(1718971200.0, 78.22, 15.65);
        close(s.sun.altitude, 34.7584 + 0.024, 0.03);
        close(s.moon.altitude, -39.5052, 0.1);
        close(s.moon.azimuth, 26.1291, 0.1);
        close(s.illumination, 0.99429, 0.001);
        for pole in [-90.0, 90.0] {
            let s = at(1718971200.0, pole, 0.0);
            close(s.sun.altitude, pole.signum() * 23.435, 0.06);
            // Rotating the reference meridian shifts both azimuths equally.
            let rotated = at(1718971200.0, pole, 90.0);
            close(s.limb_angle, rotated.limb_angle, 1e-10);
        }
    }

    #[test]
    fn equatorial_sunrise_2024_mar_20_0604_utc() {
        let sun = at(1710914640.0, 0.0, 0.0).sun;
        close(sun.azimuth, 89.9512, 0.03);
        close(sun.altitude, -0.8481 + 0.621, 0.03);
    }
}

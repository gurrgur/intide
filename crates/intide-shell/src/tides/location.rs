use std::{env, fs, path::Path};

use intide_common::config::Config;

const ZONEINFO: &str = "/usr/share/zoneinfo";

pub(super) fn coordinates(config: &Config) -> (f64, f64) {
    if config.string("appearance.tides_location") == "manual" {
        let bounded = |value: f64, limit: f64| {
            if value.is_nan() {
                0.0
            } else {
                value.clamp(-limit, limit)
            }
        };
        return (
            bounded(config.float("appearance.tides_latitude"), 90.0),
            bounded(config.float("appearance.tides_longitude"), 180.0),
        );
    }

    local_coordinates().unwrap_or_else(|| {
        // No representative city: equator, 15° per hour east of UTC (zero on error).
        let seconds = glib::DateTime::now_local().map_or(0, |now| now.utc_offset().as_seconds());
        let longitude = seconds as f64 / 240.0;
        (0.0, (longitude + 180.0).rem_euclid(360.0) - 180.0)
    })
}

fn local_coordinates() -> Option<(f64, f64)> {
    let zone = env::var("TZ").unwrap_or_else(|_| {
        fs::read_link("/etc/localtime")
            .ok()
            .and_then(|path| Some(path.to_str()?.split_once("zoneinfo/")?.1.to_owned()))
            .unwrap_or_else(|| glib::TimeZone::local().identifier().to_string())
    });
    let zone = zone.strip_prefix(':').unwrap_or(&zone);
    let zone = zone.strip_prefix("/usr/share/zoneinfo/").unwrap_or(zone);
    let zone = zone
        .strip_prefix("posix/")
        .or_else(|| zone.strip_prefix("right/"))
        .unwrap_or(zone);
    static TABLE: std::sync::OnceLock<String> = std::sync::OnceLock::new();
    let table = TABLE.get_or_init(|| {
        fs::read_to_string(Path::new(ZONEINFO).join("zone.tab")).unwrap_or_default()
    });
    lookup(table, zone).or_else(|| {
        // Resolve aliases only after checking for a city-specific entry.
        let path = Path::new(ZONEINFO).join(zone).canonicalize().ok()?;
        lookup(table, path.strip_prefix(ZONEINFO).ok()?.to_str()?)
    })
}

fn lookup(table: &str, zone: &str) -> Option<(f64, f64)> {
    let field = table
        .lines()
        .filter(|line| !line.starts_with('#'))
        .find_map(|line| {
            let mut columns = line.split('\t');
            let field = columns.nth(1)?;
            (columns.next()? == zone).then_some(field)
        })?;
    // zone.tab uses ±DDMM±DDDMM or ±DDMMSS±DDDMMSS.
    let (lat, lon) = field.split_at_checked(match field.len() {
        11 => 5,
        15 => 7,
        _ => return None,
    })?;
    Some((angle(lat, 2, 90.0)?, angle(lon, 3, 180.0)?))
}

fn angle(field: &str, width: usize, limit: f64) -> Option<f64> {
    let sign = match field.as_bytes()[0] {
        b'+' => 1.0,
        b'-' => -1.0,
        _ => return None,
    };
    let digits = &field[1..];
    if !digits.bytes().all(|b| b.is_ascii_digit()) {
        return None;
    }
    let (degrees, rest) = digits.split_at(width);
    let minutes = rest[..2].parse::<u8>().ok()?;
    let seconds = rest[2..].parse::<u8>().unwrap_or(0);
    let value = degrees.parse::<f64>().ok()? + minutes as f64 / 60.0 + seconds as f64 / 3600.0;
    (minutes < 60 && seconds < 60 && value <= limit).then_some(sign * value)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn matches_exact_zone_with_optional_comment() {
        let table = "# header\nAU\t-3157+11551\tAustralia/Perth\tWestern Australia\n";
        assert_eq!(lookup(table, "Australia/Perth"), Some((-31.95, 115.85)));
        assert_eq!(lookup(table, "Australia/Per"), None);
    }

    #[test]
    fn parses_seconds_and_negative_zero_degrees() {
        let table = "GB\t+513030-0000730\tEurope/London";
        let (lat, lon) = lookup(table, "Europe/London").unwrap();
        assert!((lat - 51.508333).abs() < 1e-6);
        assert_eq!(lon, -0.125);
    }

    #[test]
    fn rejects_invalid_coordinates() {
        for field in [
            "",
            "+9001+00000",
            "+0060-01000",
            "+000000+0000060",
            "-1234x12345",
        ] {
            assert_eq!(lookup(&format!("XX\t{field}\tTest"), "Test"), None);
        }
    }
}

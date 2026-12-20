use std::cell::RefCell;
use std::time::{Duration, Instant};

use gio::{Subprocess, SubprocessFlags, glib, prelude::*};

#[derive(Debug, Clone, Copy, Eq, PartialEq)]
pub(crate) enum Weather {
    Clear,
    Overcast,
    Rain,
    Snow,
}

const INTERVAL: Duration = Duration::from_secs(30 * 60);
const MAX_AGE: Duration = Duration::from_secs(2 * 60 * 60);
const MAX_BYTES: usize = 8192;

// All desktops poll on the same GTK thread. Throttle attempts, not just successes.
thread_local! {
    static LIVE: RefCell<Live> = RefCell::default();
}

#[derive(Default)]
struct Live {
    attempted: Option<(String, Instant)>,
    pending: Option<gio::Cancellable>,
    cached: Option<(String, Instant, Weather)>,
}

pub(super) fn cancel() {
    LIVE.with_borrow_mut(Live::cancel);
}

pub(super) fn current(mode: &str, latitude: f64, longitude: f64) -> Weather {
    let url = match mode {
        "live" if (-90.0..=90.0).contains(&latitude) && (-180.0..=180.0).contains(&longitude) => {
            Some(format!(
                "https://api.open-meteo.com/v1/forecast?latitude={latitude:.1}&longitude={longitude:.1}&current=weather_code"
            ))
        }
        _ => None,
    };
    LIVE.with_borrow_mut(|live| {
        if live
            .attempted
            .as_ref()
            .is_some_and(|(key, _)| Some(key) != url.as_ref())
        {
            live.cancel();
        }
        match url {
            Some(url) => live.poll(url, Instant::now()),
            None => match mode {
                "overcast" => Weather::Overcast,
                "rain" => Weather::Rain,
                "snow" => Weather::Snow,
                _ => Weather::Clear,
            },
        }
    })
}

impl Live {
    fn cancel(&mut self) {
        if let Some(request) = self.pending.take() {
            request.cancel();
            self.attempted = None;
        }
    }

    fn throttled(&self, url: &str, now: Instant) -> bool {
        self.attempted
            .as_ref()
            .is_some_and(|(key, at)| key == url && now.duration_since(*at) < INTERVAL)
    }

    fn poll(&mut self, url: String, now: Instant) -> Weather {
        let weather = match &self.cached {
            Some((key, at, weather)) if key == &url && now.duration_since(*at) < MAX_AGE => {
                *weather
            }
            _ => Weather::Clear,
        };
        if self.pending.is_some() || self.throttled(&url, now) {
            return weather;
        }
        self.attempted = Some((url.clone(), now));
        let cancel = gio::Cancellable::new();
        self.pending = Some(cancel.clone());
        let job = gio::spawn_blocking(move || fetch(&url, &cancel));
        glib::spawn_future_local(async move {
            let result = job.await.ok().flatten();
            LIVE.with_borrow_mut(|live| {
                if let Some((url, at)) = &live.attempted
                    && *at == now
                {
                    live.pending = None;
                    if let Some(weather) = result {
                        live.cached = Some((url.clone(), now, weather));
                    }
                }
            });
        });
        weather
    }
}

fn fetch(url: &str, cancel: &gio::Cancellable) -> Option<Weather> {
    if cancel.is_cancelled() {
        return None;
    }
    let args = [
        "curl",
        "-q",
        "--fail",
        "--silent",
        "--proto",
        "=https",
        "--max-time",
        "10",
        "--max-filesize",
        "8192",
        "--config",
        "-",
    ];
    let child = Subprocess::newv(
        &args.map(std::ffi::OsStr::new),
        SubprocessFlags::STDIN_PIPE
            | SubprocessFlags::STDOUT_PIPE
            | SubprocessFlags::STDERR_SILENCE,
    )
    .ok()?;
    // Do not publish even the rounded coordinates in the process list.
    let input = child.stdin_pipe()?;
    input
        .write_all(format!("url = \"{url}\"\n").as_bytes(), Some(cancel))
        .ok()?;
    input.close(Some(cancel)).ok()?;
    // Older curl versions only enforce --max-filesize with a known Content-Length.
    let mut body = [0; MAX_BYTES + 1];
    match child.stdout_pipe()?.read_all(&mut body[..], Some(cancel)) {
        Ok((len, None)) if len <= MAX_BYTES => {
            child.wait_check(Some(cancel)).ok()?;
            parse(&body[..len])
        }
        _ => {
            child.force_exit();
            None
        }
    }
}

fn parse(body: &[u8]) -> Option<Weather> {
    let json: serde_json::Value = serde_json::from_slice(body).ok()?;
    match json["current"]["weather_code"].as_u64()? {
        0 | 1 => Some(Weather::Clear),
        2 | 3 | 45 | 48 => Some(Weather::Overcast),
        51 | 53 | 55..=57 | 61 | 63 | 65..=67 | 80..=82 | 95..=97 | 99 => Some(Weather::Rain),
        71 | 73 | 75 | 77 | 85 | 86 => Some(Weather::Snow),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn fixed_and_invalid_modes_never_fetch() {
        for (mode, expected) in [
            ("clear", Weather::Clear),
            ("other", Weather::Clear),
            ("overcast", Weather::Overcast),
            ("rain", Weather::Rain),
            ("snow", Weather::Snow),
        ] {
            assert_eq!(current(mode, 0.0, 0.0), expected);
        }
        assert_eq!(current("live", f64::NAN, 0.0), Weather::Clear);
        assert_eq!(current("live", 0.0, 181.0), Weather::Clear);
        LIVE.with_borrow(|live| assert!(live.attempted.is_none()));
    }

    #[test]
    fn only_known_current_codes_replace_cached_weather() {
        for (code, expected) in [
            (1, Weather::Clear),
            (48, Weather::Overcast),
            (66, Weather::Rain),
            (95, Weather::Rain),
            (86, Weather::Snow),
        ] {
            let body = serde_json::json!({"current": {"weather_code": code}});
            assert_eq!(parse(body.to_string().as_bytes()), Some(expected));
        }
        assert_eq!(parse(br#"{"current":{"weather_code":100}}"#), None);
        assert_eq!(parse(br#"{"hourly":{"weather_code":[71]}}"#), None);
        assert_eq!(parse(b"{"), None);
    }

    #[test]
    fn failed_refresh_does_not_extend_cache_or_leak_across_locations() {
        let at = Instant::now();
        let mut live = Live {
            attempted: Some(("here".into(), at + MAX_AGE - Duration::from_secs(60))),
            pending: None,
            cached: Some(("here".into(), at, Weather::Snow)),
        };
        let now = at + MAX_AGE - Duration::from_secs(1);
        assert_eq!(live.poll("here".into(), now), Weather::Snow);
        assert!(!live.throttled("there", now));
        assert_eq!(live.poll("here".into(), at + MAX_AGE), Weather::Clear);
        assert!(live.attempted.unwrap().1 < now);
    }
}

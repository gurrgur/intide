//! App ID patterns for labwc window rules.

/// Error text shown to the user for an invalid pattern.
pub type RuleError = String;

/// Safe fnmatch subset: `*` and `?` wildcards, backslash-escaped literals.
pub fn validate_labwc_glob(pattern: &str) -> Result<&str, RuleError> {
    if pattern.trim().is_empty() || pattern.chars().any(|c| (c as u32) < 32) {
        return Err("Enter a non-empty, single-line app ID or pattern".into());
    }
    let mut escaped = false;
    for c in pattern.chars() {
        if escaped {
            escaped = false;
        } else if c == '\\' {
            escaped = true;
        } else if c == '[' || c == ']' {
            return Err("Use * and ? wildcards; escape literal brackets with a backslash".into());
        }
    }
    if escaped {
        return Err("A pattern cannot end with an unpaired backslash".into());
    }
    Ok(pattern)
}

/// Quote fnmatch metacharacters; labwc identifiers still match case-insensitively.
pub fn labwc_exact(app_id: &str) -> Result<String, RuleError> {
    if app_id.trim().is_empty() {
        return Err("Enter an app ID".into());
    }
    let mut out = String::with_capacity(app_id.len());
    for c in app_id.chars() {
        if matches!(c, '\\' | '*' | '?' | '[' | ']') {
            out.push('\\');
        }
        out.push(c);
    }
    validate_labwc_glob(&out)?;
    Ok(out)
}

/// Case-insensitive fnmatch of the subset accepted by [`validate_labwc_glob`],
/// as labwc matches window rule identifiers.
pub fn glob_matches(pattern: &str, text: &str) -> bool {
    #[derive(Clone, Copy)]
    enum Tok {
        Any,
        One,
        Lit(char),
    }
    let mut toks = Vec::new();
    let mut chars = pattern.chars();
    while let Some(c) = chars.next() {
        toks.push(match c {
            '*' => Tok::Any,
            '?' => Tok::One,
            '\\' => Tok::Lit(chars.next().unwrap_or('\\')),
            c => Tok::Lit(c),
        });
    }
    let text: Vec<char> = text.chars().flat_map(char::to_lowercase).collect();
    let toks: Vec<Tok> = toks
        .into_iter()
        .map(|t| match t {
            Tok::Lit(c) => Tok::Lit(c.to_lowercase().next().unwrap_or(c)),
            t => t,
        })
        .collect();
    // Iterative wildcard matching with backtracking to the last `*`.
    let (mut p, mut t) = (0usize, 0usize);
    let mut star: Option<(usize, usize)> = None;
    while t < text.len() {
        match toks.get(p) {
            Some(Tok::Any) => {
                star = Some((p, t));
                p += 1;
            }
            Some(Tok::One) => {
                p += 1;
                t += 1;
            }
            Some(Tok::Lit(c)) if *c == text[t] => {
                p += 1;
                t += 1;
            }
            _ => match star {
                Some((sp, st)) => {
                    p = sp + 1;
                    t = st + 1;
                    star = Some((sp, st + 1));
                }
                None => return false,
            },
        }
    }
    toks[p..].iter().all(|t| matches!(t, Tok::Any))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn globs() {
        assert!(validate_labwc_glob("*chrome-*").is_ok());
        assert!(validate_labwc_glob("a[b]").is_err());
        assert!(validate_labwc_glob("a\\").is_err());
        assert!(validate_labwc_glob(" ").is_err());
        assert_eq!(labwc_exact("a*b[c]").unwrap(), "a\\*b\\[c\\]");
        assert!(glob_matches("*chrome-*", "Google-Chrome-Beta"));
        assert!(glob_matches("code", "Code"));
        assert!(!glob_matches("code", "codes"));
        assert!(glob_matches("a\\*b", "a*b"));
        assert!(!glob_matches("a\\*b", "axb"));
        assert!(glob_matches("f?o*", "foobar"));
    }
}

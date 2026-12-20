"""App ID patterns for labwc window rules."""


def validate_labwc_glob(pattern):
    """Safe fnmatch subset: * and ? wildcards, backslash-escaped literals."""
    if not isinstance(pattern, str) or not pattern.strip() or any(ord(c) < 32 for c in pattern):
        raise ValueError("Enter a non-empty, single-line app ID or pattern")
    escaped = False
    for char in pattern:
        if escaped:
            escaped = False
        elif char == "\\":
            escaped = True
        elif char in "[]":
            raise ValueError("Use * and ? wildcards; escape literal brackets with a backslash")
    if escaped:
        raise ValueError("A pattern cannot end with an unpaired backslash")
    return pattern


def labwc_exact(app_id):
    """Quote fnmatch metacharacters; labwc identifiers still match case-insensitively."""
    if not isinstance(app_id, str) or not app_id.strip():
        raise ValueError("Enter an app ID")
    return validate_labwc_glob("".join("\\" + char if char in "\\*?[]" else char for char in app_id))

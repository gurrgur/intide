"""Edit Wayfire view criteria made of app IDs, such as windeco/outline_views:

    app_id is "chromium" | app_id is "code"

Terms that are not a plain `app_id is "..."` (titles, `&`, parentheses) are kept
verbatim, so hand-written rules survive edits made in Settings.
"""

import re

_APP_ID = re.compile(r'^app_id\s+is\s+"((?:[^"\\]|\\.)*)"$')
_APP_ID_PART = re.compile(r'^app_id\s+contains\s+"((?:[^"\\]|\\.)*)"$')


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


def split_terms(criteria):
    """Top-level `|` alternatives; the whole string if it can't be split safely."""
    text = (criteria or "").strip()
    if not text or text == "none":
        return []
    terms, buf, depth, quoted, escaped = [], [], 0, False, False
    for ch in text:
        if quoted:
            if escaped:
                escaped = False
            elif ch == "\\":
                escaped = True
            elif ch == '"':
                quoted = False
        elif ch == '"':
            quoted = True
        elif ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
            if depth < 0:
                return [text]
        elif ch == "|" and depth == 0:
            terms.append("".join(buf).strip())
            buf = []
            continue
        buf.append(ch)
    if quoted or depth:
        return [text]
    terms.append("".join(buf).strip())
    return [t for t in terms if t]


def app_id_of(term):
    """The app ID of a plain `app_id is "..."` term, else None."""
    m = _APP_ID.match(term.strip())
    if not m:
        return None
    return re.sub(r"\\(.)", r"\1", m.group(1))


def app_id_part_of(term):
    """The text of a plain `app_id contains "..."` term, else None."""
    m = _APP_ID_PART.match(term.strip())
    if not m:
        return None
    return re.sub(r"\\(.)", r"\1", m.group(1))


def matches(criteria, app_id):
    """Whether one of the plain app ID terms covers this app ID."""
    for term in split_terms(criteria):
        if app_id_of(term) == app_id:
            return True
        part = app_id_part_of(term)
        if part and part in app_id:
            return True
    return False


def app_term(app_id):
    escaped = app_id.replace("\\", "\\\\").replace('"', '\\"')
    return f'app_id is "{escaped}"'


def join_terms(terms):
    terms = [t for t in terms if t.strip()]
    return " | ".join(terms) if terms else "none"


def add_app(criteria, app_id):
    terms = split_terms(criteria)
    if any(app_id_of(t) == app_id for t in terms):
        return join_terms(terms)
    return join_terms(terms + [app_term(app_id)])


def remove_term(criteria, term):
    return join_terms([t for t in split_terms(criteria) if t != term])

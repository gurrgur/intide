"""Client of the labwc profile editor in intide-helper (Rust).

The Rust editor is the only code that writes the Intide labwc profile (rc.xml,
environment, themerc-override): the shell uses it directly and Settings goes
through ``intide-helper labwc query|apply``. This class keeps the editor's API:
values are read once when it is created, changes are collected and written
together by ``save()``, which refuses to overwrite a profile changed since it
was read.
"""

import json
import os
import shutil
import subprocess


# Per-app rule settings and their values ("default" writes nothing). Rules
# also carry "touchpad_scroll", a factor for touchpad scrolling (1.0: none),
# and "outline_radius", the corners of an outline-only frame (None: the theme's).
APP_RULE_FIELDS = {
    "frame": ("default", "outline", "no-titlebar", "normal"),
    "titlebar": ("default", "light", "dark"),
    "vrr": ("default", "never"),
    "tearing": ("default", "no", "fullscreen", "always"),
}


class LabwcError(OSError):
    pass


def _is_glob(pattern):
    """Whether a labwc identifier is a pattern (unescaped * or ?)."""
    escaped = False
    for char in pattern:
        if escaped:
            escaped = False
        elif char == "\\":
            escaped = True
        elif char in "*?":
            return True
    return False


def helper_path():
    override = os.environ.get("INTIDE_HELPER")
    if override:
        return override
    for root in ("/usr/lib/intide", "/usr/libexec/intide", "/usr/local/lib/intide"):
        path = os.path.join(root, "intide-helper")
        if os.access(path, os.X_OK):
            return path
    return shutil.which("intide-helper") or "intide-helper"


def _raise(reply):
    message = reply.get("error") or "labwc profile editor failed"
    kind = reply.get("kind")
    if kind == "invalid":
        raise ValueError(message)
    if kind == "unsupported":
        raise NotImplementedError(message)
    if kind == "missing":
        raise FileNotFoundError(message)
    raise LabwcError(message)


def _run(args, request=None):
    try:
        result = subprocess.run([helper_path(), "labwc", *args],
                                input=json.dumps(request) if request is not None else None,
                                capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.SubprocessError) as error:
        raise LabwcError(f"Cannot run intide-helper: {error}") from error
    try:
        reply = json.loads(result.stdout or "{}")
    except ValueError:
        reply = {}
    if result.returncode != 0 or reply.get("result") == "error":
        if not reply:
            reply = {"error": (result.stderr or "").strip() or f"intide-helper exited with {result.returncode}"}
        _raise(reply)
    return reply


class LabwcConfig:
    def __init__(self, path=None, *, overview_available=None):
        self._args = []
        if path is not None:
            self._args += ["--dir", os.fspath(path)]
        if overview_available is None:
            from intide.common.overview import available
            overview_available = available()
        self._args += ["--overview", "yes" if overview_available else "no"]
        self.reload()

    def reload(self):
        state = _run(["query", *self._args])
        self._revision = state["revision"]
        self._options = state["options"]
        self._supported = set(state["supported"])
        self._rules = [dict(rule) for rule in state["app_rules"]]
        self._tablets = [dict(t) for t in state.get("tablets", [])]
        self._touch = [tuple(item) for item in state.get("touch_outputs", [])]
        self._shortcuts = state.get("shortcuts", {})
        self._custom = state.get("custom_shortcuts", [])
        self._set = []
        self._remove = []
        self._new_rules = None
        self._new_tablets = None
        self._new_touch = []
        self._new_shortcuts = []
        self._new_custom = None
        self._unbind = []

    def supports(self, section, key):
        return f"{section}/{key}" in self._supported

    def get(self, section, key, default=None):
        value = self._options.get(f"{section}/{key}")
        return default if value is None else value

    def _check(self, request):
        """Validate a change now, like a local editor would; nothing is written."""
        _run(["apply", *self._args, "--dry-run", "--no-reload"], request)

    def set(self, section, key, value):
        if not self.supports(section, key):
            raise NotImplementedError(f"{section}/{key} is unavailable with labwc")
        item = [f"{section}/{key}", str(value)]
        self._check({"set": [item]})
        self._set.append(item)

    def remove(self, section, key):
        if not self.supports(section, key):
            raise NotImplementedError(f"{section}/{key} is unavailable with labwc")
        self._remove.append(f"{section}/{key}")

    def app_rules(self):
        """Ordered per-app rules: dicts of identifier (native glob) and each
        APP_RULE_FIELDS setting. Unrelated user rules are never edited."""
        rules = self._rules if self._new_rules is None else self._new_rules
        return [dict(rule) for rule in rules]

    def set_app_rules(self, rules):
        rules = [{"identifier": rule.get("identifier"),
                  **{field: rule.get(field, "default") for field in APP_RULE_FIELDS},
                  "touchpad_scroll": rule.get("touchpad_scroll", 1.0),
                  "outline_radius": rule.get("outline_radius")} for rule in rules]
        if any(not isinstance(rule["identifier"], str) for rule in rules):
            raise ValueError("Every app rule needs an app ID or pattern")
        for rule in rules:
            factor = rule["touchpad_scroll"]
            if isinstance(factor, bool) or not isinstance(factor, (int, float)):
                raise ValueError(f"Touchpad scroll speed for {rule['identifier']} must be a number")
            rule["touchpad_scroll"] = float(factor)
        self._check({"app_rules": rules})
        # The editor orders them as labwc applies them: patterns first.
        self._new_rules = sorted(rules, key=lambda rule: not _is_glob(rule["identifier"]))

    def outline_rules(self):
        """(native glob, outlined) for rules choosing a frame."""
        return [(rule["identifier"], rule["frame"] in ("outline", "no-titlebar"))
                for rule in self.app_rules() if rule["frame"] != "default"]

    def set_outline_rules(self, rules):
        """Set frames from (glob, outlined) pairs, keeping each rule's other
        settings; a rule disappears only when nothing is left in it."""
        rules = [(pattern, enabled) for pattern, enabled in rules]
        if any(not isinstance(p, str) or type(e) is not bool for p, e in rules):
            raise ValueError("Outline rules need unique patterns and boolean enabled values")
        existing = {rule["identifier"]: rule for rule in self.app_rules()}
        result = []
        for pattern, enabled in rules:
            rule = dict(existing.get(pattern) or {"identifier": pattern})
            rule["frame"] = "outline" if enabled else "normal"
            result.append(rule)
        named = {pattern for pattern, _ in rules}
        for pattern, rule in existing.items():
            if pattern not in named:
                rule = dict(rule, frame="default")
                if any(rule[field] != "default" for field in APP_RULE_FIELDS) \
                        or rule.get("touchpad_scroll", 1.0) != 1.0 or rule.get("outline_radius") is not None:
                    result.append(rule)
        self.set_app_rules(result)

    def tablets(self):
        """Per-device tablet settings: dicts of name, output, rotate,
        mouse_emulation, relative, sensitivity, min_pressure, max_pressure."""
        tablets = self._tablets if self._new_tablets is None else self._new_tablets
        return [dict(t) for t in tablets]

    def set_tablets(self, tablets):
        """Replace every per-device tablet entry; missing fields are defaults."""
        tablets = [dict(t) for t in tablets]
        self._check({"tablets": tablets})
        self._new_tablets = tablets

    def touch_outputs(self):
        """{touch device name: output} for mapped touchscreens."""
        mapping = dict(self._touch)
        for device, output in self._new_touch:
            mapping.pop(next((d for d in mapping if d.lower() == device.lower()), device), None)
            if output:
                mapping[device] = output
        return mapping

    def set_touch_output(self, device, output):
        """Map a touchscreen to one output; "" spans every display."""
        item = [device, output or ""]
        self._check({"touch_outputs": [item]})
        self._new_touch.append(item)

    def shortcuts(self):
        """{id: {"keys", "default", "is_default"}} of the shortcuts labwc can
        bind as read; ids are intide.common.keybinds.SHORTCUTS. Pending changes
        show their keys; is_default is known after save()."""
        result = {sid: dict(s) for sid, s in self._shortcuts.items()}
        for sid, keys in self._new_shortcuts:
            result[sid]["keys"] = list(keys)
        return result

    def set_shortcut(self, shortcut, keys):
        """Bind a shortcut to labwc keys ("W-e"); no keys disables it."""
        item = [shortcut, list(keys)]
        self._check({"shortcuts": [item]})
        self._new_shortcuts.append(item)

    def unbind_default(self, key):
        """Unbind one of labwc's own keybinds (a conflict with labwc_default),
        so another shortcut can have its key; applied before shortcut changes."""
        self._check({"unbind_defaults": [key]})
        self._unbind.append(key)

    def custom_shortcuts(self):
        """Custom shortcuts in order: dicts of name, command and key (None: unbound)."""
        custom = self._custom if self._new_custom is None else self._new_custom
        return [dict(s) for s in custom]

    def set_custom_shortcuts(self, shortcuts):
        """Replace every custom shortcut; the n-th one is written over the n-th
        existing one."""
        shortcuts = [{"name": s["name"], "command": s["command"], "key": s.get("key")} for s in shortcuts]
        self._check({"custom_shortcuts": shortcuts})
        self._new_custom = shortcuts

    def conflicts(self, keys, shortcut=None, custom=None):
        """For each key, the keybind binding it as labwc compares keys (as
        read), apart from the shortcut id or custom shortcut index being
        edited: a dict of key (as written), shortcut (id or None), custom
        (index or None), labwc_default (one of labwc's own keybinds) and
        action (of those and other bindings), or None."""
        request = {"conflicts": {"keys": list(keys), "shortcut": shortcut, "custom": custom}}
        return _run(["apply", *self._args, "--dry-run", "--no-reload"], request)["conflicts"]

    @property
    def dirty(self):
        return bool(self._set or self._remove or self._new_rules is not None
                    or self._new_tablets is not None or self._new_touch
                    or self._new_shortcuts or self._new_custom is not None or self._unbind)

    def save(self, *, reload_compositor=True):
        if not self.dirty:
            return
        request = {"revision": self._revision, "set": self._set, "remove": self._remove}
        if self._new_rules is not None:
            request["app_rules"] = self._new_rules
        if self._new_tablets is not None:
            request["tablets"] = self._new_tablets
        if self._new_touch:
            request["touch_outputs"] = self._new_touch
        if self._unbind:
            request["unbind_defaults"] = self._unbind
        if self._new_shortcuts:
            request["shortcuts"] = self._new_shortcuts
        if self._new_custom is not None:
            request["custom_shortcuts"] = self._new_custom
        args = list(self._args) + ([] if reload_compositor else ["--no-reload"])
        _run(["apply", *args], request)
        self.reload()


def sync_theme():
    """Bring labwc's theme, palette and title font in line with GSettings."""
    try:
        result = subprocess.run([helper_path(), "theme-sync-labwc"], capture_output=True, text=True, timeout=10)
    except (OSError, subprocess.SubprocessError) as error:
        raise LabwcError(f"Cannot run intide-helper: {error}") from error
    if result.returncode != 0:
        raise LabwcError(result.stderr.strip() or "labwc theme sync failed")

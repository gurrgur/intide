"""Small Ini-compatible editor for the WFDE labwc profile.

Writes preferences, not device acknowledgements. Unmapped Wayfire options fail
explicitly. Existing XML bindings, rules and unrelated theme/environment keys stay.
"""

from copy import deepcopy
import math
import os
from pathlib import Path
import re
import signal
import tempfile
import xml.etree.ElementTree as ET

_PALETTE_ENTRY = "# wfde:palette "
_OUTLINE_START = "wfde:outline:start"
_OUTLINE_END = "wfde:outline:end"
DEFAULT_OUTLINE_PATTERNS = (
    "chromium", "google-chrome", "google-chrome-beta", "google-chrome-unstable",
    "code", "com.microsoft.VSCode", "obsidian", "md.obsidian.Obsidian", "Zotero",
    "*chrome-*", "*msedge-*", "*brave-*",
)

# Per-app rules in the WFDE block: each setting's values and the windowRule
# attributes they write. "default" writes nothing, so other rules apply.
APP_RULE_FIELDS = {
    "frame": {
        "default": {},
        "outline": {"outlineFrame": "yes"},
        # The app draws no titlebar (labwc says it decorates) and labwc only an outline.
        "no-titlebar": {"serverDecoration": "no", "outlineFrame": "yes"},
        "normal": {"outlineFrame": "no"},
    },
    "titlebar": {"default": {}, "light": {"titlebarTheme": "light"}, "dark": {"titlebarTheme": "dark"}},
    "vrr": {"default": {}, "never": {"adaptiveSync": "no"}},
}
_APP_RULE_ATTRIBUTES = {"identifier"} | {name for values in APP_RULE_FIELDS.values()
                                         for attributes in values.values() for name in attributes}


def _app_rule_from_node(node):
    attributes = dict(node.attrib)
    identifier = attributes.pop("identifier", None)
    if node.tag != "windowRule" or identifier is None or len(node) or set(attributes) - _APP_RULE_ATTRIBUTES:
        return None
    rule = {"identifier": identifier}
    for field, values in APP_RULE_FIELDS.items():
        names = {name for attrs in values.values() for name in attrs}
        mine = {name: value for name, value in attributes.items() if name in names}
        rule[field] = next((value for value, attrs in values.items() if attrs == mine), None)
        if rule[field] is None:
            return None
    return rule


def _is_glob(pattern):
    escaped = False
    for char in pattern:
        if escaped:
            escaped = False
        elif char == "\\":
            escaped = True
        elif char in "*?":
            return True
    return False


_ENV = {
    "xkb_layout": "XKB_DEFAULT_LAYOUT", "xkb_variant": "XKB_DEFAULT_VARIANT",
    "xkb_options": "XKB_DEFAULT_OPTIONS", "cursor_theme": "XCURSOR_THEME",
    "cursor_size": "XCURSOR_SIZE",
}
_XML = {
    ("input", "kb_repeat_rate"): "keyboard/repeatRate",
    ("input", "kb_repeat_delay"): "keyboard/repeatDelay",
    ("input", "kb_numlock_default_state"): "keyboard/numlock",
    ("windeco", "shadows"): "theme/dropShadows",
    ("labwc", "corner_radius"): "theme/cornerRadius",
    ("labwc", "theme_name"): "theme/name",
    ("labwc", "switcher_style"): "windowSwitcher/osd/@style",
    ("display", "vrr_mode"): "core/adaptiveSync",
}
OVERVIEW_FIELDS = {
    "enabled": "enabled", "include_minimized": "includeMinimized",
    "middle_click_close": "middleClickClose", "fingers": "fingers",
    "invert": "invert", "workspace_swipe": "workspaceSwipe",
}
OVERVIEW_DEFAULTS = {"enabled": "true", "include_minimized": "true",
    "middle_click_close": "true", "fingers": "3", "invert": "false", "workspace_swipe": "true"}
_XML.update({("overview", key): "core/overview/" + field for key, field in OVERVIEW_FIELDS.items()})
_DEVICE = {
    "left_handed_mode": ("non-touch", "leftHanded"),
    "middle_emulation": ("non-touch", "middleEmulation"),
    "mouse_cursor_speed": ("non-touch", "pointerSpeed"),
    "mouse_accel_profile": ("non-touch", "accelProfile"),
    "mouse_scroll_speed": ("non-touch", "scrollFactor"),
    "mouse_natural_scroll": ("non-touch", "naturalScroll"),
    "touchpad_cursor_speed": ("touchpad", "pointerSpeed"),
    "touchpad_accel_profile": ("touchpad", "accelProfile"),
    "touchpad_scroll_speed": ("touchpad", "scrollFactor"),
    "natural_scroll": ("touchpad", "naturalScroll"),
    "disable_touchpad_while_typing": ("touchpad", "disableWhileTyping"),
    "disable_touchpad_while_mouse": ("touchpad", "sendEventsMode"),
    "tap_to_click": ("touchpad", "tap"),
    "tap_and_drag": ("touchpad", "tapAndDrag"),
    "drag_lock": ("touchpad", "dragLock"),
    "click_method": ("touchpad", "clickMethod"),
    "scroll_method": ("touchpad", "scrollMethod"),
    "3fg_drag": ("touchpad", "threeFingerDrag"),
}
_ENUM = {
    "mouse_accel_profile": {"default": None, "adaptive": "adaptive", "flat": "flat"},
    "touchpad_accel_profile": {"default": None, "adaptive": "adaptive", "flat": "flat"},
    "click_method": {"default": None, "button-areas": "buttonAreas", "clickfinger": "clickfinger"},
    "scroll_method": {"default": None, "two-finger": "twofinger", "edge": "edge", "none": "none"},
    "3fg_drag": {"default": None, "3fg-drag-enabled-3fg": "3", "3fg-drag-enabled-4fg": "4",
                 "3fg-drag-disabled": "no"},
    # labwc-wfde defaults to fullscreen; "always" keeps VRR on where a display allows it.
    "vrr_mode": {"fullscreen": None, "always": "yes"},
}
_BOOL = {"left_handed_mode", "middle_emulation", "mouse_natural_scroll", "natural_scroll",
         "disable_touchpad_while_typing", "disable_touchpad_while_mouse", "tap_to_click",
         "tap_and_drag", "drag_lock", "kb_numlock_default_state", "shadows",
         "enabled", "include_minimized", "middle_click_close", "invert", "workspace_swipe"}
_THEME = {
    "border_width": "border.width",
    "active_border_color": "window.active.border.color",
    "inactive_border_color": "window.inactive.border.color",
    "active_title_color": "window.active.title.bg.color",
    "inactive_title_color": "window.inactive.title.bg.color",
    "active_text_color": "window.active.label.text.color",
    "inactive_text_color": "window.inactive.label.text.color",
    "active_button_color": "window.active.button.unpressed.image.color",
    "inactive_button_color": "window.inactive.button.unpressed.image.color",
    "osd_background_color": "osd.bg.color",
    "osd_text_color": "osd.label.text.color",
    "osd_border_color": "osd.border.color",
    "switcher_selection_color": "osd.window-switcher.style-thumbnail.item.active.border.color",
    "switcher_selection_background_color": "osd.window-switcher.style-thumbnail.item.active.bg.color",
    "classic_selection_color": "osd.window-switcher.style-classic.item.active.border.color",
    "classic_selection_background_color": "osd.window-switcher.style-classic.item.active.bg.color",
}


def canonical_binding(key):
    """Compare native modifier order/case without rewriting user bindings."""
    parts = key.casefold().split("-")
    return "-".join(sorted(parts[:-1]) + parts[-1:])


def config_dir():
    from wfde import CONFIG_DIR
    return Path(os.environ.get("WFDE_LABWC_CONFIG", os.path.join(CONFIG_DIR, "labwc")))


def reconfigure():
    """Never signal every compositor or report hardware acceptance."""
    pid = os.environ.get("LABWC_PID", "")
    if not pid.isdecimal() or int(pid) <= 1:
        raise OSError("Preferences saved, but labwc was not reconfigured: LABWC_PID is unavailable")
    try:
        os.kill(int(pid), signal.SIGHUP)
    except OSError as error:
        raise OSError(f"Preferences saved, but labwc reconfigure failed: {error}") from error


def _read(path):
    if path.is_symlink():
        raise ValueError(f"Refusing symlinked labwc configuration: {path}")
    try:
        return path.read_bytes()
    except FileNotFoundError:
        return None


def _atomic_write(path, data):
    fd, temporary = tempfile.mkstemp(prefix="." + path.name + ".", dir=path.parent)
    try:
        with os.fdopen(fd, "wb") as stream:
            stream.write(data)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        if os.path.exists(temporary):
            os.unlink(temporary)


class LabwcConfig:
    def __init__(self, path=None, *, overview_available=None):
        self._overview_available = overview_available
        self.directory = Path(path) if path is not None else config_dir()
        self.path = self.directory / "rc.xml"
        self.reload()

    def reload(self):
        self.original = {name: _read(self.directory / name)
                         for name in ("rc.xml", "environment", "themerc-override")}
        if self.original["rc.xml"] is None:
            raise FileNotFoundError(f"Labwc profile not initialized: {self.path}")
        parser = ET.XMLParser(target=ET.TreeBuilder(insert_comments=True))
        try:
            self.root = ET.fromstring(self.original["rc.xml"], parser=parser)
        except ET.ParseError as error:
            raise ValueError(f"Invalid labwc rc.xml: {error}") from error
        if self.root.tag != "labwc_config":
            raise ValueError("Expected labwc_config root in rc.xml")
        self.lines = {name: (self.original[name] or b"").decode("utf-8").splitlines()
                      for name in ("environment", "themerc-override")}
        self.dirty = set()

    def supports(self, section, key):
        if section == "overview":
            from wfde.common.overview import available
            supported = self._overview_available if self._overview_available is not None else available()
            return supported and key in OVERVIEW_FIELDS
        return ((section, key) in _XML or
                (section == "input" and (key in _ENV or key in _DEVICE)) or
                (section == "labwc" and key in _THEME))

    def _outline_block(self):
        for parent in self.root.findall("windowRules"):
            start = end = None
            for index, node in enumerate(parent):
                if node.tag is ET.Comment and node.text.strip() == _OUTLINE_START:
                    if start is not None:
                        raise ValueError("Duplicate WFDE outline rule markers; repair rc.xml before editing")
                    start = index
                if node.tag is ET.Comment and node.text.strip() == _OUTLINE_END:
                    if end is not None:
                        raise ValueError("Duplicate WFDE outline rule markers; repair rc.xml before editing")
                    end = index
            if start is not None or end is not None:
                if start is None or end is None or end <= start:
                    raise ValueError("Invalid WFDE outline rule markers; repair rc.xml before editing")
                for node in list(parent)[start + 1:end]:
                    if _app_rule_from_node(node) is None:
                        raise ValueError("Custom content inside WFDE outline block; move it outside before editing")
                return parent, start, end
        return None

    def app_rules(self):
        """Ordered per-app rules: dicts of identifier (native glob) and each
        APP_RULE_FIELDS setting. Unrelated user rules are never edited."""
        block = self._outline_block()
        if block is None:
            return []
        parent, start, end = block
        return [_app_rule_from_node(node) for node in list(parent)[start + 1:end]]

    def set_app_rules(self, rules):
        from wfde.common.view_rules import validate_labwc_glob
        rules = [dict(rule) for rule in rules]
        seen = set()
        for rule in rules:
            pattern = rule.get("identifier")
            validate_labwc_glob(pattern)
            if pattern.casefold() in seen:
                raise ValueError("App rules need unique app IDs or patterns")
            seen.add(pattern.casefold())
            for field, values in APP_RULE_FIELDS.items():
                rule.setdefault(field, "default")
                if rule[field] not in values:
                    raise ValueError(f"Invalid {field} for {pattern}: {rule[field]}")
        # Later rules win in labwc: specific app IDs follow broad patterns.
        rules.sort(key=lambda rule: not _is_glob(rule["identifier"]))
        nodes = []
        for rule in rules:
            attributes = {"identifier": rule["identifier"]}
            for field, values in APP_RULE_FIELDS.items():
                attributes.update(values[rule[field]])
            nodes.append(ET.Element("windowRule", attributes))
        self._replace_outline_block(nodes)

    def outline_rules(self):
        """(native glob, outlined) for rules choosing a frame."""
        return [(rule["identifier"], rule["frame"] in ("outline", "no-titlebar"))
                for rule in self.app_rules() if rule["frame"] != "default"]

    def set_outline_rules(self, rules):
        """Set frames from (glob, outlined) pairs, keeping other settings."""
        from wfde.common.view_rules import validate_labwc_glob
        rules = list(rules)
        seen = set()
        for pattern, enabled in rules:
            validate_labwc_glob(pattern)
            if type(enabled) is not bool or pattern.casefold() in seen:
                raise ValueError("Outline rules need unique patterns and boolean enabled values")
            seen.add(pattern.casefold())
        existing = {rule["identifier"]: rule for rule in self.app_rules()}
        result = []
        for pattern, enabled in rules:
            rule = dict(existing.get(pattern, {"identifier": pattern}))
            rule["frame"] = "outline" if enabled else "normal"
            result.append(rule)
        # Rules without a frame setting stay; dropped frames are removed.
        result += [rule for pattern, rule in existing.items()
                   if pattern not in dict(rules) and rule["frame"] == "default"]
        self.set_app_rules(result)

    def _replace_outline_block(self, rules):
        block = self._outline_block()
        if block is None:
            parent = self.root.find("windowRules")
            if parent is None:
                parent = ET.SubElement(self.root, "windowRules")
            start = len(parent)
        else:
            parent, start, end = block
            for node in list(parent)[start:end + 1]:
                parent.remove(node)
        nodes = [ET.Comment(_OUTLINE_START), *rules, ET.Comment(_OUTLINE_END)]
        for offset, node in enumerate(nodes):
            parent.insert(start + offset, node)
        self.dirty.add("rc.xml")

    def initialize_preferences(self):
        """Fill WFDE defaults and retire obsolete defaults, preserving custom configuration."""
        for keyboard in self.root.findall("keyboard"):
            for binding in keyboard.findall("keybind[@key='C-S-i']"):
                actions = list(binding)
                if (binding.attrib == {"key": "C-S-i"} and len(actions) == 1
                        and actions[0].tag == "action" and not len(actions[0])
                        and actions[0].attrib == {"name": "PerformanceInspector"}):
                    keyboard.remove(binding)
                    self.dirty.add("rc.xml")
        for section, key, value in (("labwc", "theme_name", "WFDE"),
                                    ("windeco", "shadows", "true")):
            if self.get(section, key) is None:
                self.set(section, key, value)
        theme = self.root.find("theme")
        generic_font = any("place" not in node.attrib for node in theme.findall("font"))
        if not generic_font:
            for place, size in (("ActiveWindow", 9), ("InactiveWindow", 9), ("OnScreenDisplay", 10)):
                if theme.find(f"font[@place='{place}']") is None:
                    font = ET.SubElement(theme, "font", place=place)
                    ET.SubElement(font, "name").text = "Segoe UI"
                    ET.SubElement(font, "size").text = str(size)
                    self.dirty.add("rc.xml")
        if self.root.find("windowSwitcher") is None:
            self.root.append(ET.fromstring('<windowSwitcher preview="no" outlines="no">'
                '<osd show="yes" style="thumbnail" output="focused" thumbnailLabelFormat="%T"/>'
                '</windowSwitcher>'))
            self.dirty.add("rc.xml")
        if self._outline_block() is None:
            external = self.root.findall("windowRules/windowRule[@outlineFrame]")
            self.set_outline_rules([] if external else [(p, True) for p in DEFAULT_OUTLINE_PATTERNS])

    def initialize_overview(self):
        """Install defaults once after runtime negotiation, preserving later user edits."""
        if not self.supports("overview", "enabled"):
            return
        marker = "wfde:overview-defaults-v1"
        if any(node.tag is ET.Comment and (node.text or "").strip() == marker for node in self.root.iter()):
            return
        # Behavior defaults belong to the compositor. Writing them here would
        # turn implicit defaults into user preferences and block opt-in imports.
        keyboard = self.root.find("keyboard")
        if keyboard is None:
            keyboard = ET.SubElement(self.root, "keyboard")
        existing = self.root.findall("keyboard/keybind")
        # An existing overview shortcut is deliberate: do not add competing defaults.
        if not any(b.find("action[@name='ToggleOverview']") is not None for b in existing):
            occupied = {canonical_binding(b.get("key", "")) for b in existing}
            for key in ("W-w", "W-Tab"):
                if canonical_binding(key) not in occupied:
                    keyboard.append(ET.Comment("wfde:overview-binding:" + key))
                    ET.SubElement(ET.SubElement(keyboard, "keybind", key=key), "action", name="ToggleOverview")
        keyboard.append(ET.Comment(marker))
        self.dirty.add("rc.xml")

    def _node(self, section, key, create=False):
        if section == "input" and key in _DEVICE:
            category, child = _DEVICE[key]
            parent = self.root.find(f"libinput/device[@category='{category}']")
            if parent is None:
                fallback = next((node for node in self.root.findall("libinput/device")
                                 if node.get("category", "default") == "default"), None)
                if create:
                    libinput = self.root.find("libinput")
                    if libinput is None:
                        libinput = ET.SubElement(self.root, "libinput")
                    # Explicit categories stop matching fallback; retain its other preferences.
                    parent = deepcopy(fallback) if fallback is not None else ET.Element("device")
                    parent.set("category", category)
                    libinput.append(parent)
                else:
                    parent = fallback
            if parent is None:
                return None
            node = parent.find(child)
            if node is None and create:
                node = ET.SubElement(parent, child)
            return node
        path = _XML[(section, key)].split("/")
        if path[-1].startswith("@"):
            path = path[:-1]
        node = self.root
        for tag in path:
            child = node.find(tag)
            if child is None:
                if not create:
                    return None
                child = ET.SubElement(node, tag)
            node = child
        return node

    def _line_key(self, section, key):
        if section == "input" and key in _ENV:
            return "environment", _ENV[key], "="
        if section == "labwc" and key in _THEME:
            return "themerc-override", _THEME[key], ":"
        return None

    def get(self, section, key, default=None):
        if not self.supports(section, key):
            return default
        line_key = self._line_key(section, key)
        if line_key:
            name, field, delimiter = line_key
            values = [line.split(delimiter, 1)[1].strip() for line in self.lines[name]
                      if delimiter in line and line.split(delimiter, 1)[0].strip() == field]
            return values[-1] if values else default
        node = self._node(section, key)
        attribute = _XML.get((section, key), "").rsplit("/", 1)[-1]
        if attribute.startswith("@"):
            return node.get(attribute[1:], default) if node is not None else default
        if node is None or node.text is None:
            return default
        raw = node.text.strip()
        if key == "3fg_drag" and raw.lower() == "yes":
            return "3fg-drag-enabled-3fg"
        if key == "vrr_mode":
            # "no" leaves VRR on wherever a display allows it, like "yes"
            return "fullscreen" if raw.lower() == "fullscreen" else "always"
        if key in _ENUM:
            return next((k for k, v in _ENUM[key].items() if v == raw), default)
        if key == "disable_touchpad_while_mouse":
            return "true" if raw == "disabledOnExternalMouse" else "false"
        if key in _BOOL:
            if raw.lower() == "timeout":  # Not equivalent to persistent drag lock.
                return default
            return "true" if raw.lower() in ("true", "yes", "on", "1") else "false"
        return raw

    def set(self, section, key, value):
        if not self.supports(section, key):
            raise NotImplementedError(f"{section}/{key} is unavailable with labwc")
        value = str(value)
        if any(c in value for c in "\n\r\x00"):
            raise ValueError("Configuration values must be single-line text")
        if key in _BOOL:
            if value.lower() not in ("true", "false", "yes", "no", "on", "off", "1", "0"):
                raise ValueError(f"Invalid boolean for {section}/{key}")
            enabled = value.lower() in ("true", "yes", "on", "1")
            if key == "disable_touchpad_while_mouse":
                value = "disabledOnExternalMouse" if enabled else "yes"
            elif key == "kb_numlock_default_state":
                value = "on" if enabled else "off"
            else:
                value = "yes" if enabled else "no"
        elif section == "overview" and key == "fingers":
            if not value.isdecimal() or not 2 <= int(value) <= 5:
                raise ValueError("Overview fingers must be an integer from 2 to 5")
            value = str(int(value))
        elif key == "switcher_style":
            if value not in ("classic", "thumbnail"):
                raise ValueError("Switcher style must be classic or thumbnail")
        elif key in _ENUM:
            if value not in _ENUM[key]:
                raise ValueError(f"Invalid value for {section}/{key}: {value}")
            value = _ENUM[key][value]
            if value is None:
                self.remove(section, key)
                return
        elif key in ("mouse_cursor_speed", "touchpad_cursor_speed", "mouse_scroll_speed", "touchpad_scroll_speed"):
            number = float(value)
            in_range = -1 <= number <= 1 if "cursor" in key else number > 0
            if not math.isfinite(number) or not in_range:
                raise ValueError(f"Invalid speed for {section}/{key}")
        elif key in ("cursor_size", "kb_repeat_rate", "kb_repeat_delay", "corner_radius", "border_width"):
            number = int(value)
            if number < 0 or (key == "cursor_size" and number == 0):
                raise ValueError(f"Invalid size/rate for {section}/{key}")
            if key == "cursor_size" and not self.get("input", "cursor_theme"):
                self.set("input", "cursor_theme", os.environ.get("XCURSOR_THEME") or "default")
        elif section == "labwc" and key.endswith("_color"):
            if not re.fullmatch(r"#[0-9a-fA-F]{6}(?:[0-9a-fA-F]{2})?", value):
                raise ValueError("Expected #rrggbb or #rrggbbaa color")
        line_key = self._line_key(section, key)
        if line_key:
            name, field, delimiter = line_key
            if name == "themerc-override":
                self.lines[name] = [line for line in self.lines[name]
                                    if not line.startswith(_PALETTE_ENTRY + field + ":")]
            self.lines[name] = [line for line in self.lines[name]
                                if line.split(delimiter, 1)[0].strip() != field]
            self.lines[name].append(f"{field}{delimiter}{value}")
            self.dirty.add(name)
        else:
            node = self._node(section, key, create=True)
            attribute = _XML.get((section, key), "").rsplit("/", 1)[-1]
            if attribute.startswith("@"):
                node.set(attribute[1:], value)
            else:
                node.text = value
            self.dirty.add("rc.xml")

    def remove(self, section, key):
        if not self.supports(section, key):
            raise NotImplementedError(f"{section}/{key} is unavailable with labwc")
        line_key = self._line_key(section, key)
        if line_key:
            name, field, delimiter = line_key
            if name == "themerc-override":
                self.lines[name] = [line for line in self.lines[name]
                                    if not line.startswith(_PALETTE_ENTRY + field + ":")]
            self.lines[name] = [line for line in self.lines[name]
                                if line.split(delimiter, 1)[0].strip() != field]
            self.dirty.add(name)
        else:
            node = self._node(section, key)
            attribute = _XML.get((section, key), "").rsplit("/", 1)[-1]
            if node is not None and attribute.startswith("@"):
                node.attrib.pop(attribute[1:], None)
                self.dirty.add("rc.xml")
                return
            if node is not None:
                node = self._node(section, key, create=True)
                for parent in self.root.iter():
                    if node in list(parent):
                        parent.remove(node)
                        break
                self.dirty.add("rc.xml")

    TITLE_FONT_PLACES = ("ActiveWindow", "InactiveWindow")
    FONT_WEIGHTS = ("thin", "ultralight", "light", "semilight", "book", "normal", "medium",
                    "semibold", "bold", "ultrabold", "heavy", "ultraheavy")
    FONT_SLANTS = ("normal", "italic", "oblique")

    def set_title_font(self, family, size, weight="normal", slant="normal"):
        """Title bar font for both active states. Written after any generic
        <font> so it wins: labwc applies font elements in document order."""
        family = str(family).strip()
        if not family or any(c in family for c in "\n\r\x00"):
            raise ValueError("Invalid font family")
        size = float(size)
        if not 1 <= size <= 72:
            raise ValueError("Invalid font size")
        if weight not in self.FONT_WEIGHTS or slant not in self.FONT_SLANTS:
            raise ValueError("Invalid font weight or slant")
        size_text = f"{size:g}"
        theme = self.root.find("theme")
        if theme is None:
            theme = ET.SubElement(self.root, "theme")
        wanted = [(place, family, size_text, weight, slant) for place in self.TITLE_FONT_PLACES]
        current = []
        for node in theme.findall("font"):
            if node.get("place") in self.TITLE_FONT_PLACES:
                current.append((node.get("place"), node.findtext("name"), node.findtext("size"),
                                node.findtext("weight", "normal"), node.findtext("slant", "normal")))
        fonts = list(theme.findall("font"))
        trailing = fonts[-len(self.TITLE_FONT_PLACES):] if len(fonts) >= len(self.TITLE_FONT_PLACES) else []
        in_place = [n.get("place") for n in trailing] == list(self.TITLE_FONT_PLACES)
        if current == wanted and in_place:
            return
        for node in fonts:
            if node.get("place") in self.TITLE_FONT_PLACES:
                theme.remove(node)
        for place in self.TITLE_FONT_PLACES:
            font = ET.SubElement(theme, "font", place=place)
            for tag, text in (("name", family), ("size", size_text),
                              ("weight", weight), ("slant", slant)):
                ET.SubElement(font, tag).text = text
        self.dirty.add("rc.xml")

    def sync_palette(self, palette):
        """Replace only marked, unchanged WFDE colors; unmarked overrides belong to users."""
        desired = {}
        for key, value in palette.items():
            if (key not in _THEME or not key.endswith("_color") or not isinstance(value, str)
                    or not re.fullmatch(r"#[0-9a-fA-F]{6}(?:[0-9a-fA-F]{2})?", value)):
                raise ValueError(f"Invalid palette entry: {key}")
            desired[_THEME[key]] = value
        original = self.lines["themerc-override"]
        lines = []
        index = 0
        while index < len(original):
            line = original[index]
            if line.startswith(_PALETTE_ENTRY):
                expected = line[len(_PALETTE_ENTRY):]
                index += 1
                if index < len(original) and original[index] == expected:
                    index += 1
                # An edited value loses ownership; its line is retained on the next pass.
                continue
            lines.append(line)
            index += 1
        user_fields = {line.split(":", 1)[0].strip() for line in lines
                       if ":" in line and not line.lstrip().startswith("#")}
        # Pre-marker generated colors are indistinguishable from user overrides: never guess.
        for field, value in desired.items():
            if field not in user_fields:
                line = f"{field}:{value}"
                lines.extend((_PALETTE_ENTRY + line, line))
        if lines != original:
            self.lines["themerc-override"] = lines
            self.dirty.add("themerc-override")

    def save(self, *, reload_compositor=True):
        if not self.dirty:
            return
        # Check every source before writing, avoiding stale editors clobbering settings.
        for name, original in self.original.items():
            if _read(self.directory / name) != original:
                raise OSError("Labwc configuration changed; reopen Settings and retry")
        for name in sorted(self.dirty):
            data = (ET.tostring(self.root, encoding="utf-8", xml_declaration=True) + b"\n"
                    if name == "rc.xml" else ("\n".join(self.lines[name]) + "\n").encode("utf-8"))
            try:
                _atomic_write(self.directory / name, data)
            except OSError as error:
                raise OSError(f"Could not save all labwc preferences; reopen Settings: {error}") from error
        self.reload()
        if reload_compositor:
            reconfigure()

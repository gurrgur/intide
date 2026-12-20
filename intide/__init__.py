"""intide — a Windows 10/11 style desktop environment; experimental labwc port."""

import os

VERSION = "0.1.0"

# Data files (CSS, icons, default configs). Installed builds set INTIDE_DATA_DIR;
# a source checkout uses the repo's data/ directory.
DATA_DIR = os.environ.get("INTIDE_DATA_DIR") or os.path.join(
    os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "data")

CONFIG_DIR = os.path.join(
    os.environ.get("XDG_CONFIG_HOME") or os.path.expanduser("~/.config"), "intide")


def data_path(*parts):
    return os.path.join(DATA_DIR, *parts)

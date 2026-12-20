"""The session's compositor config: the labwc profile editor."""


def compositor_config(path=None):
    from intide.common.labwc_config import LabwcConfig
    return LabwcConfig(path)


def set_options(options, path=None):
    """Set {"section/key": value} in one write."""
    ini = compositor_config(path)
    for full, value in options.items():
        section, key = full.split("/", 1)
        ini.set(section, key, value)
    ini.save()

"""Select an isolated compositor/build for renderer smoke tests."""
import os
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
BUILD = Path(os.environ.get("WFDE_TEST_BUILD_DIR", ROOT / "build"))
WAYFIRE = os.environ.get("WFDE_TEST_WAYFIRE", "wayfire")
RENDERER = os.environ.get("WFDE_TEST_RENDERER", "gles2")


def check_renderer(compositor, log_path):
    if RENDERER != "vulkan":
        return
    assert "The vulkan renderer is only experimental" in log_path.read_text(), "Vulkan was not initialized"
    libraries = {Path(line.split()[-1]).name for line in
                 Path(f"/proc/{compositor.pid}/maps").read_text().splitlines()
                 if "/libwlroots" in line}
    assert libraries and all(name.startswith("libwlroots-vkfx-") for name in libraries), libraries
    print("PASS Vulkan renderer active with wlroots-vkfx only")

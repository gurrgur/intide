"""Disposable Wayfire: native enumeration, topology restore and reload safety.

Run after meson compile: python tests/display_profiles_headless.py [build-dir]
"""
import json
from pathlib import Path
import time

from display_fallback import run, settle
from view_picker import until


def request(name, enabled=True, width=900, height=700, x=0):
    return dict(name=name, enabled=enabled, width=width, height=height, refresh=60000,
                x=x, y=0, scale=1.0, transform=0, vrr=False)


single = [dict(request("HEADLESS-1", width=1280, height=720), scale=1.25, transform=5)]
docked = [request("HEADLESS-1", False), request("HEADLESS-2", width=800, height=600)]
config_path = None


def prepare(config):
    global config_path
    config_path = config
    config.write_text(config.read_text().replace("mode = off", "mode = 1280x720@60000") +
                      "\n[output:HEADLESS-2]\nmode = 800x600@60000\n")
    Path(str(config) + ".outputs.json").write_text(json.dumps([single, docked]))


def scenario(ipc):
    def outputs():
        reply = ipc.call("wfde/list-outputs")
        assert reply["result"] == "ok", reply
        return {o["name"]: o for o in reply["outputs"]}

    def restored():
        head = outputs().get("HEADLESS-1", {})
        return head.get("enabled") and head.get("scale") == 1.25 and head.get("transform") == "flipped-90"

    until(restored)
    head = outputs()["HEADLESS-1"]
    assert head["vrr_available"] is False
    assert any(m["current"] and m["width"] == 1280 and m["height"] == 720 for m in head["modes"])
    assert head["position"] == {"x": 0, "y": 0}
    reply = ipc.call("wayfire/create-headless-output", {"width": 800, "height": 600})
    assert reply.get("result") == "ok", reply
    assert reply["output"]["name"] == "HEADLESS-2", reply
    settle(ipc, ["HEADLESS-2"])
    assert set(outputs()) == {"HEADLESS-1", "HEADLESS-2"}, "Disabled heads must remain discoverable"
    ipc.call("wayfire/destroy-headless-output", {"output": "HEADLESS-2"})
    until(restored)
    # A later unrelated INI edit must not replace the standalone layout with dock settings.
    with config_path.open("a") as file:
        file.write("\n[input]\nxkb_layout = us\n")
    time.sleep(1)
    assert restored()
    print("native output discovery and standalone/dock profile restore passed")


if __name__ == "__main__":
    run("ipc ipc-rules wfde", scenario, prepare)

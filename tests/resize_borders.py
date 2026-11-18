"""Headless resize drags: python tests/resize_borders.py [build-dir].

Uses the same Wayfire, stipc and checkerboard client as fractional_scale.py.
"""
import math
import time

import fractional_scale as fixture


def resize_borders(ipc, place, _shot, outline, band):
    def drag(edge_x, edge_y, distance, resize):
        view = place(103, 79, 401, 301)
        g = view["geometry"]
        x = math.floor(g["x"] - distance) if edge_x < 0 else (
            math.ceil(g["x"] + g["width"] + distance) if edge_x > 0 else round(g["x"] + g["width"] / 2))
        y = math.floor(g["y"] - distance) if edge_y < 0 else (
            math.ceil(g["y"] + g["height"] + distance) if edge_y > 0 else round(g["y"] + g["height"] / 2))

        def dimensions():
            v = next(v for v in ipc.call("window-rules/list-views") if v["id"] == view["id"])
            return v["geometry"]["width"], v["geometry"]["height"]

        before = dimensions()
        ipc.call("stipc/move_cursor", dict(x=x, y=y))
        ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="press"))
        for step in range(1, 7):
            ipc.call("stipc/move_cursor", dict(x=x + edge_x * step * 4, y=y + edge_y * step * 4))
        ipc.call("stipc/feed_button", dict(combo="BTN_LEFT", mode="release"))
        if resize:
            expected = (24 * abs(edge_x), 24 * abs(edge_y))

            def correct():
                dw, dh = (a - b for a, b in zip(dimensions(), before))
                return abs(dw - expected[0]) <= 2 and abs(dh - expected[1]) <= 2

            try:
                fixture.until(correct, timeout=2)
            except AssertionError as exc:
                raise AssertionError(f"wrong resize at {fixture.SCALE:g}x, outline={outline}, "
                                     f"edges={(edge_x, edge_y)}, {before} -> {dimensions()}") from exc
        else:
            time.sleep(.25)
            assert dimensions() == before, f"resized outside the configured band at {fixture.SCALE:g}x"

    if band:
        for edges in ((0, -1), (-1, 0), (1, 0), (0, 1), (-1, -1), (1, 1)):
            drag(*edges, band - 1, resize=True)
        drag(1, 0, band + 2, resize=False)
        # A drag starting inside the client must not start a resize.
        drag(1, 0, -4, resize=False)
    else:
        drag(0, -1, 2, resize=False)


if __name__ == "__main__":
    for fixture.SCALE in (1, 1.25, 1.5, 2):
        for outline, band in ((False, 7), (True, 7), (False, 0)):
            rule = "outline_views" if outline else "forced_views"
            fixture.session(True, lambda ipc, place, shot: resize_borders(ipc, place, shot, outline, band),
                            extra_config=f'[windeco]\n{rule} = app_id is "crisp"\nshadows = false\n'
                                         f'resize_border = {band}\n',
                            plugins="ipc ipc-rules stipc resize windeco",
                            client_env={"CHECKER_MARGIN": "13"} if outline else None)
        print(f"Resize borders passed at {fixture.SCALE:g}x", flush=True)

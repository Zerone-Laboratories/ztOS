#!/usr/bin/env python3
"""A live OpenCV window from the phone's cameras.

    python3 opencv-demo.py [main|wide|front] [pictures per second]

Keys: 1 plain, 2 edges, 3 movement, 4 corner points, c next camera,
f focus, s save a picture, q quit. A tap or click goes to the next effect.
"""
import sys
import time

import cv2
import numpy as np

import d2scam

NAMES = list(d2scam.CAMERAS)
EFFECTS = ["plain", "edges", "movement", "corners"]


def edges(frame, _):
    grey = cv2.GaussianBlur(cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY), (5, 5), 0)
    out = frame // 3
    out[cv2.Canny(grey, 30, 90) > 0] = (0, 255, 120)
    return out


def movement(frame, state):
    if "bg" not in state:
        state["bg"] = cv2.createBackgroundSubtractorMOG2(200, 40)
    mask = cv2.morphologyEx(state["bg"].apply(frame), cv2.MORPH_OPEN, np.ones((5, 5), np.uint8))
    mask = cv2.dilate(cv2.threshold(mask, 200, 255, cv2.THRESH_BINARY)[1], None, iterations=4)
    for c in cv2.findContours(mask, cv2.RETR_EXTERNAL, cv2.CHAIN_APPROX_SIMPLE)[0]:
        if cv2.contourArea(c) > 1500:
            x, y, w, h = cv2.boundingRect(c)
            cv2.rectangle(frame, (x, y), (x + w, y + h), (0, 200, 255), 3)
    return frame


def corners(frame, state):
    if "orb" not in state:
        state["orb"] = cv2.ORB_create(400)
    grey = cv2.cvtColor(frame, cv2.COLOR_BGR2GRAY)
    return cv2.drawKeypoints(frame, state["orb"].detect(grey), None, (0, 255, 0))


RUN = {"edges": edges, "movement": movement, "corners": corners}


def main():
    name = sys.argv[1] if len(sys.argv) > 1 else "wide"
    if name not in NAMES:
        sys.exit(__doc__)
    fps = float(sys.argv[2]) if len(sys.argv) > 2 else 60       # more is darker
    ui = {"effect": 0}

    def tap(event, *_):
        if event == cv2.EVENT_LBUTTONDOWN:
            ui["effect"] = (ui["effect"] + 1) % len(EFFECTS)

    cv2.namedWindow("camera", cv2.WINDOW_NORMAL)
    cv2.setMouseCallback("camera", tap)
    cam, state, last, rate = d2scam.Camera(name, mode="fast", fps=fps), {}, time.time(), 0.0
    try:
        while True:
            ok, frame = cam.read()
            if not ok:
                sys.exit("the camera stopped")
            effect = EFFECTS[ui["effect"]]
            if effect in RUN:
                frame = RUN[effect](frame, state)
            now = time.time()
            rate, last = rate * 0.9 + 0.1 / max(now - last, 1e-3), now
            cv2.putText(frame, f"{name} {effect} {rate:.0f}/s", (16, 40),
                        cv2.FONT_HERSHEY_SIMPLEX, 1, (255, 255, 255), 2, cv2.LINE_AA)
            cv2.imshow("camera", frame)
            key = cv2.waitKey(1) & 0xff
            if key in (ord("q"), 27) or cv2.getWindowProperty("camera", cv2.WND_PROP_VISIBLE) < 1:
                break
            if ord("1") <= key <= ord("4"):
                ui["effect"] = key - ord("1")
            elif key == ord("c"):
                cam.release()
                name, state = NAMES[(NAMES.index(name) + 1) % len(NAMES)], {}
                cam = d2scam.Camera(name, mode="fast", fps=fps)
            elif key == ord("f") and name != "wide":
                cam.autofocus()
            elif key == ord("s"):
                cv2.imwrite(time.strftime("camera-%Y%m%d-%H%M%S.jpg"), frame)
    finally:
        cam.release()
        cv2.destroyAllWindows()


if __name__ == "__main__":
    main()

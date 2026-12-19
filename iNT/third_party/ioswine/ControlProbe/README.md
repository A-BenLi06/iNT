# ControlProbe

The four files `main.m`, `Info.plist`, `UIKit.tbd` and `libobjc.tbd` are unchanged from [dipa-studio/ioswine tests/apps/ControlProbe](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/ControlProbe) at revision `6abc931e37d9c687ef03eb7d73f2ecf081ef236a`. They are covered by the [MIT license](../LICENSE).

Run `.venv/Scripts/python.exe tests/taplamp.py` from the project root to build both apps. ControlProbe uses the [TapLamp](../TapLamp) copy of `UIKitAPI.h`, `CoreFoundation.tbd` and `libSystem.tbd` from the same revision. The IPA contains just the ARM64 executable and the original Info.plist. Its bundle identifier is `org.ioswine.fixture.controlprobe`.

## Interaction checks

Use a portrait window 360 points wide. Coordinates are in UIKit points from the upper left. Each row describes the expected result on a fresh launch, following the [upstream checks](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/ControlProbe/README.md).

| Control | Tap (x, y) | Expected visual result | Expected callback |
| --- | --- | --- | --- |
| Button | (120, 150) | The title changes to **Button tapped** | `ControlProbe: button touchUpInside` |
| Switch | (303, 253) | The knob moves and the background turns green | `ControlProbe: switch valueChanged=1` |
| Right segment | (195, 340) | **Right** becomes selected | `ControlProbe: segment valueChanged=1` |

Each action should log its callback once. A second switch tap should return the background to white and log `ControlProbe: switch valueChanged=0`. The window also logs the touch phases, timestamps and recognizers before dispatching each event.

# EditProbe

The files `main.m`, `EditAPI.h`, `Info.plist` and `UIKit.tbd` are unchanged from [ioswine's EditProbe](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/EditProbe). The [Foundation link stub](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/NetProbe/Foundation.tbd) comes from NetProbe at the same revision, `6abc931e37d9c687ef03eb7d73f2ecf081ef236a`. Copyright © 2026 ioswine contributors, distributed under the [MIT license](../LICENSE).

Run `.venv/Scripts/python.exe tests/taplamp.py` from the project root. The build checks the upstream file hashes and reuses the [TapLamp](../TapLamp) copies of `UIKitAPI.h`, `libobjc.tbd`, `CoreFoundation.tbd` and `libSystem.tbd`, following the [upstream build inputs](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/Makefile#L508-L513). The output `build/EditProbe.ipa` contains the ARM64 executable and the original property list. Its bundle identifier is `org.ioswine.fixture.editprobe`.

## Interaction checks

Use a portrait window 360 points wide. Tap the center of each control, measured in points from the upper left.

| Control | Center | Expected behavior |
| --- | --- | --- |
| Read-only | (99, 96) | The text is selectable and read-only. |
| Secure | (261, 96) | The field masks its contents. |
| Source | (180, 192) | The prefilled text field receives focus. |
| Destination | (180, 312) | The initially empty text field receives focus. |
| Multiline | (180, 470) | The editable text view starts with two lines. |

For example, tapping Destination should log `EditProbe: focus field=destination`. Typing a character should log `EditProbe: edit field=destination` with the updated text length. These checks use ordinary UIKit callbacks. The upstream private clipboard replay tools are separate from this IPA.

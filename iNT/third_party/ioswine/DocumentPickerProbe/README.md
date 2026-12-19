# DocumentPickerProbe

`main.m`, `Info.plist`, `UIKit.tbd` and `UniformTypeIdentifiers.tbd` come unchanged from [ioswine's DocumentPickerProbe](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/DocumentPickerProbe) at revision `6abc931e37d9c687ef03eb7d73f2ecf081ef236a`. Copyright © 2026 ioswine contributors, distributed under the [MIT license](../LICENSE).

Run `.venv/Scripts/python.exe tests/taplamp.py` from the project root. The build follows [probe.mk](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/DocumentPickerProbe/probe.mk), reusing the [TapLamp](../TapLamp) headers and link stubs and the NetProbe Foundation stub in [EditProbe](../EditProbe). It verifies the input hashes and puts the ARM64 executable and original property list into `build/DocumentPickerProbe.ipa`. The bundle identifier is `org.ioswine.fixture.documentpickerprobe`.

## Interaction checks

Tap **Files** in the top third of the window. The app requests `UTTypePlainText` and logs the opening number, initialization, presentation and normalized sheet center. Dismiss the picker between attempts. The following requests repeat in order.

| Opening | Request | Delegate |
| --- | --- | --- |
| 1 | Copy one file | Yes |
| 2 | Open multiple files in place | Yes |
| 3 | Copy one file | No |

On the first two attempts, verify a single `cancel=` or `pick=` log with `current=1`. The third attempt has no delegate callback. After dismissal, tap **Presenter taps** in the middle third and check for `modal=0` and the expected cancellation and selection counts. **Unrelated alert** in the bottom third presents a separate alert with an **OK** button.

The upstream copy check requires the guest environment variable `IOSWINE_DOCPICKER_FIXTURE_BYTES=1`. With the 17 bytes `b"ioswine picker\0\xff\n"` in the selected file, the delegate reads the returned file URL using `NSData` and should report `copy fileURL=1 bytes=17 exact=1`.

# PhotoPickerProbe

The five inputs `main.m`, `Info.plist`, `pixel.inc`, `PhotosUI.tbd` and `UIKit.tbd` are unchanged from [ioswine's PhotoPickerProbe](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/PhotoPickerProbe) at revision `6abc931e37d9c687ef03eb7d73f2ecf081ef236a`. Copyright © 2026 ioswine contributors, distributed under the [MIT license](../LICENSE).

Run `.venv/Scripts/python.exe -B tests/taplamp.py` from the project root. The build checks the input hashes and follows the dependencies of the upstream [probe.mk](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/PhotoPickerProbe/probe.mk). The shared UIKit header, libobjc, CoreFoundation and libSystem stubs are in [TapLamp](../TapLamp). The NetProbe Foundation stub is in [EditProbe](../EditProbe). The resulting `build/PhotoPickerProbe.ipa` contains only the ARM64 executable and the original property list. Its bundle identifier is `org.ioswine.fixture.photopickerprobe`.

## Interaction checks

The blue top half presents `PHPickerViewController` with an image filter and a selection limit of one. The black lower half presents `UIImagePickerController` with the photo library source. Each callback reports the opening number and whether the picker matches the object the app presented.

The expected file is the 69-byte, 1×1 PNG encoded in `pixel.inc`. The upstream [replay script](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/PhotoPickerProbe/replay.py) decodes it with `bytes(int(x, 16) for x in path.read_text().split(","))`.

| API | Selection | Cancellation |
| --- | --- | --- |
| PhotosUI | One result, followed by a provider completion with `png=1 bytes=69 exact=1 error=0` after dismissal | Zero results, no provider completion |
| UIImagePicker | `typeImage=1 pixel=1 fileURL=1 bytes=69 exact=1`, then dismissal with `restored=1` | One cancellation callback, then dismissal with `restored=1` |

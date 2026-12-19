# ModalProbe

`main.m` and `Info.plist` are unchanged from [ioswine's ModalProbe](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/ModalProbe) at revision `6abc931e37d9c687ef03eb7d73f2ecf081ef236a`. Copyright © 2026 ioswine contributors, distributed under the [MIT license](../LICENSE).

Run `.venv/Scripts/python.exe -B tests/taplamp.py` from the project root. The builder checks the SHA-256 hashes and uses [TapLamp](../TapLamp)'s copy of the upstream UIKit header and four linker stubs. The resulting `build/ModalProbe.ipa` contains the ARM64 executable and the original property list. Its bundle identifier is `org.ioswine.fixture.modalprobe`.

## Interaction checks

The upper blue button presents an orange page sheet. The lower black button presents a purple full-screen controller. Tap the colored area outside the white card to dismiss the controller. Check that both buttons return and can be tapped again.

The app logs the call and completion of each UIKit transition. To verify motion, also inspect intermediate frames for a moving edge in each direction. The card has its own 1.2-second scale animation and can move independently of the controller.

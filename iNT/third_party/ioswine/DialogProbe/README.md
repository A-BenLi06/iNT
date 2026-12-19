# DialogProbe

`main.m` and `Info.plist` are unchanged from [ioswine's DialogProbe](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/DialogProbe) at revision `6abc931e37d9c687ef03eb7d73f2ecf081ef236a`. Copyright © 2026 ioswine contributors, distributed under the [MIT license](../LICENSE).

Run `.venv/Scripts/python.exe -B tests/taplamp.py` from the project root. The builder checks the SHA-256 hashes and uses [TapLamp](../TapLamp)'s copy of the upstream UIKit header and four linker stubs. The resulting `build/DialogProbe.ipa` contains the ARM64 executable and the original property list. Its bundle identifier is `org.ioswine.fixture.dialogprobe`.

## Interaction checks

The upper blue button opens **Alert probe** in the center. The lower black button opens **Sheet probe** near the bottom. Check the title and both actions before choosing one. The application logs a presentation completion before the action callback.

**Apply** turns the triggering button green. **Cancel** turns it yellow. Check that the other half keeps its previous state, the dialog disappears and the same button can open it again. Each selection should produce one action log entry.

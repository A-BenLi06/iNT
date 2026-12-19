# TapLamp

These files come from [dipa-studio/ioswine](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/TapLamp) at revision `6abc931e37d9c687ef03eb7d73f2ecf081ef236a`, under the [MIT license](../LICENSE).

The app source, Info.plist, UIKitAPI.h and three framework and runtime stubs come from `tests/apps/TapLamp`. The fourth stub is [tests/libsys/libSystem.tbd](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/libsys/libSystem.tbd). All seven files are unchanged. The stubs supply link-time declarations. Only the ARM64 executable and the original Info.plist go into the IPA.

Run `.venv/Scripts/python.exe tests/taplamp.py` from the project root after setting up the build tools. The script follows the upstream `taplamp-app` Makefile target and writes `build/TapLamp.ipa`.

The scene delegate creates a full-screen button. A tap at its center toggles the background from blue to yellow, then back to blue on the next tap. Sample a patch one quarter of the way across and down the content area to avoid the title. The [upstream acceptance test](https://github.com/dipa-studio/ioswine/blob/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/apps/TapLamp/README.md) requires a difference of at least 100 between blue and both other channels in 8-bit RGB, with blue highest when off and lowest when on.

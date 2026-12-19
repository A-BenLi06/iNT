# SQLite WAL probe

The source and SQLite link stub are unchanged from [ioswine tests/libsys](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/tests/libsys) at revision 6abc931e37d9c687ef03eb7d73f2ecf081ef236a. Copyright © 2026 ioswine contributors, distributed under the [MIT license](../LICENSE). The build reuses the same revision's libSystem stub from [TapLamp](../TapLamp/libSystem.tbd).

Run `.venv/Scripts/python.exe tests/sqlite.py .cache/sysroot` from the project root. An optional `--host PATH` selects a different Windows executable. The probe opens a new database in a temporary app home, exercises timed file locks and two SQLite writers in WAL mode, and reads the committed row. After the guest exits, Python checks the database independently.

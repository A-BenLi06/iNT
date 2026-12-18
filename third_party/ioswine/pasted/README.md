The SDK-free declarations and link stubs are from
[`guest/pasteboard` at ioswine 6abc931e](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/guest/pasteboard).
`libobjc.tbd` adds the two synchronization functions for peer replacement.
`libSystem.tbd` adds write for startup diagnostics and omits the host transport imports.
`provider.m` keeps the XPC handshake, lazy data request and cleanup.
The provider must match the board owner's process ID. The injected version
uses the local PID. The separate worker binds to the first authenticated
WSM task for the lifetime of its private session.
It uses the upstream 256 KiB limit locally and checks the interface factory.
The guest service in `src/guest/pasteboard.m` adapts
`tests/apps/PasteboardProbe/pasted/service.m` and the representation checks
from `guest/pasteboard/pasted.m`. It has no host clipboard transport.

Copyright (c) 2026 ioswine contributors. Distributed under the [MIT license](../LICENSE).

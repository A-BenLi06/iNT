Adapted from [dipa-studio/ioswine](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/loader), revision 6abc931e37d9c687ef03eb7d73f2ecf081ef236a. See [LICENSE](LICENSE).

- slice.hpp extracts the thin/fat slice selector and required declarations from macho.c and macho.h into a C++ namespace.
- fixups.hpp adapts the classic bind and rebase opcode loops to bounded spans and a callback. It does not dereference guest addresses on the host.

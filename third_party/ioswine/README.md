Adapted from [dipa-studio/ioswine](https://github.com/dipa-studio/ioswine/tree/6abc931e37d9c687ef03eb7d73f2ecf081ef236a/loader), revision 6abc931e37d9c687ef03eb7d73f2ecf081ef236a. See [LICENSE](LICENSE).

- slice.hpp extracts the thin/fat slice selector and required declarations from macho.c and macho.h into a C++ namespace.
- fixups.hpp adapts the classic bind and rebase opcode loops to bounded spans and a callback. It does not dereference guest addresses on the host.
- chains.hpp adapts macho_chained_fixup and fixup_chain for file-backed PTR_64, PTR_64_OFFSET, ARM64E, ARM64E_USERLAND and ARM64E_USERLAND24 pages. The runtime supplies the symbol resolver and fixup budget.
- dsc.hpp adapts loader/dsc.c cache structures and slide v5 pointer decoding to private guest pages. pac.hpp follows pac_discriminator in loader/macho.h. The runtime executes PAC and AUT in Unicorn with per-process guest keys.
- The cache install-name index, path trie lookup, __LINKEDIT translation and re-export traversal in src/cache.hpp and src/link.hpp follow loader/dsc.c. Our implementation uses bounded reads and shares trie decoding with the bundle linker.

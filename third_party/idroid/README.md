# iDroid

Files from [tiann/iDroid](https://github.com/tiann/iDroid/tree/a64df1cec9600a74c423cf9f0f61a056b09be953) at a64df1cec9600a74c423cf9f0f61a056b09be953. See [LICENSE](LICENSE). Changes are listed below.

- kernel/macho.h and tests/host/machotest.cpp provide the Mach-O command reader and its upstream regression tests. Replaced the compiler-specific memcpy builtin with standard C++ memcpy on 2026-12-15 for MSVC.
- kernel/vm.h, kernel/path.h and kernel/darwin.h supply guest address ranges, page size, path limit, errno values and mmap flags. The Linux host implementations are not linked.
- On 2026-12-16, inlined is_heap_tag from kernel/vm.cpp in kernel/vm.h. The Mach VM fast paths in src/process.hpp adapt kernel/mach.cpp and kernel/vm.cpp to the common Windows and Unicorn page table.
- kernel/gen/trap_names.inc supplies the generated BSD and Mach syscall IDs.
- kernel/sysctl_reply.h and tests/host/sysctltest.cpp are the upstream OID reply helper and its tests. src/sysctl.hpp adapts the lookup and typed read behavior from kernel/bsd_sysctl.cpp to guest memory. ARM feature bit positions and the byte count follow XNU osfmk/arm/cpu_capabilities_public.h and bsd/kern/kern_mib.c.
- kernel/gen/mig_names.inc and tests/abi/expected/taskdyld.txt are the upstream generated MIG table and ABI reference. src/mig.hpp, src/ports.hpp and src/image.hpp adapt the simple reply layout, vector dispatch and __all_image_info discovery from kernel/mig.cpp, kernel/mach.cpp and kernel/loader.cpp. tests/guest/taskinfo.c exercises the cases in tests/abi/taskdyld.c without the Apple SDK.
- kernel/commpage.h adapts kernel/commpage.cpp and kernel/commpage.h on 2026-12-15. It uses the Windows host clocks and the guest's CPU count, memory budget, TLS and PAC support. The ARM time and platform traps in src/process.hpp follow kernel/trap.cpp.
- src/sysroot.hpp adapts the shared_cache_dir search from kernel/loader.cpp and the macOS directory search from tools/fwprep/cache.go. iUWP reads original cache files without applying the Linux host patches.
- tools/firmware adapts the range checks in docker/fetch-firmware.py and the volume reader in tools/fwprep/image.go. tools/build-firmware.ps1 takes go.mod, go.sum and the MIT-licensed tools/fwprep/aea (from blacktop/ipsw v3.1.758) from this commit. The build copies the AEA license to build/aea-LICENSE.
- The dynamic loader's apple vector and thread self send-right handling follow kernel/loader.cpp and kernel/mach.cpp, with Windows file IDs and system randomness. Compared the ABI against Apple XNU f6217f891ac0bb64f3d375211650a4c1ff8ca1ea (bsd/kern/kern_exec.c and bsd/dev/random/randomdev.c).
- kernel/ipc_types.h contains declarations extracted from kernel/ipc.h on 2026-12-15. It omits the Linux-specific trap context and unrelated declarations.
- scripts/ipa_preflight.py is scripts/ipa-preflight.py with return values added on 2026-12-15 for the bundle metadata and verified ARM64 slices.

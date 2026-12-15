use std::io::{self, Write};
use wsm::{Engine, Machine, Memory};

const TEXT: u64 = 0x1_0000_0000;
const DATA: u64 = 0x4000;
const MESSAGE: &[u8] = b"Hello from WSM arm64!\n";
const SVC: u32 = 0xd400_1001; // svc #0x80

fn demo(engine: Engine) -> Result<Machine, String> {
    let words = [
        0xd280_0010, // movz x16, #0
        0xd100_7210, // sub  x16, x16, #28   (task_self_trap)
        SVC,
        0x9100_0009, // add  x9, x0, #0      (keep the port name)
        0xd280_008a, // movz x10, #4
        0xf100_054a, // subs x10, x10, #1
        0x54ff_ffe1, // b.ne -4
        0xd280_0020, // movz x0, #1          (stdout)
        0xd288_0001, // movz x1, #0x4000
        0xd280_0002 | ((MESSAGE.len() as u32) << 5),
        0xd280_0090, // movz x16, #4         (write)
        SVC,
        0x9100_000b, // add  x11, x0, #0     (bytes written)
        0xd280_0000, // movz x0, #0
        0xd280_0030, // movz x16, #1         (exit)
        SVC,
    ];
    let mut data = Memory::new(DATA, 16384);
    assert!(data.write(DATA, MESSAGE));
    let mut vm = Machine::new(TEXT, &words, data)?;
    if vm.run(engine, 1000)? != Some(0)
        || vm.cpu.x[9] == 0
        || vm.cpu.x[10] != 0
        || vm.cpu.x[11] != MESSAGE.len() as u64
        || vm.kernel.stdout != MESSAGE
    {
        return Err(format!("{engine:?} guest result mismatch"));
    }
    Ok(vm)
}

fn main() -> Result<(), String> {
    let reference = demo(Engine::Interpreter)?;
    #[cfg(all(windows, target_arch = "x86_64"))]
    {
        let native = demo(Engine::Jit)?;
        if native.cpu != reference.cpu
            || native.kernel != reference.kernel
            || native.memory != reference.memory
        {
            return Err("JIT and interpreter disagree".into());
        }
        println!(
            "Windows x64 JIT matches interpreter. task_self={:#x}, write={}, exit=0",
            native.cpu.x[9], native.cpu.x[11]
        );
    }
    #[cfg(not(all(windows, target_arch = "x86_64")))]
    eprintln!("Interpreter only. The JIT requires Windows x64.");
    io::stdout()
        .write_all(&reference.kernel.stdout)
        .map_err(|e| e.to_string())
}

#[test]
fn demo_exits_cleanly() {
    main().unwrap();
}

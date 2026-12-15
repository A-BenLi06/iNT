//! Same A64 countdown with an empty or reused block cache, no OS calls.
#[cfg(all(windows, target_arch = "x86_64"))]
fn main() {
    use std::{hint::black_box, time::Instant};
    use wsm::{Engine, Machine, Memory};
    const PC: u64 = 0x10000;
    const CODE: [u32; 2] = [0xf100_0400, 0x54ff_ffe1]; // subs x0,x0,#1 / b.ne -4
    let make = || Machine::new(PC, &CODE, Memory::new(0, 0)).unwrap();
    let sample = |m: &mut Machine, engine: Engine, iterations: u64| {
        m.cpu.pc = PC;
        m.cpu.x[0] = black_box(iterations);
        let start = Instant::now();
        let status = m.run(engine, 2 * iterations);
        let ns = start.elapsed().as_nanos();
        assert_eq!(status, Ok(None));
        assert_eq!((m.cpu.pc, m.cpu.x[0], m.cpu.nzcv), (PC + 8, 0, 0x6000_0000));
        ns
    };
    let mut hot = make();
    sample(&mut hot, Engine::Jit, 100);
    println!("A64 countdown, median / P95 ns per run, 41 samples");
    for n in [1, 1_000, 100_000, 1_000_000] {
        let mut results = [[0; 41]; 3];
        for i in 0..41 {
            let mut cold = make();
            let mut reference = make();
            for index in 0..3 {
                let mode = (i + index) % 3;
                results[mode][i] = match mode {
                    0 => sample(&mut reference, Engine::Interpreter, n),
                    1 => sample(&mut cold, Engine::Jit, n),
                    _ => sample(&mut hot, Engine::Jit, n),
                };
            }
        }
        print!("{n:>8} iterations");
        for (name, mut values) in ["interp", "jit-empty", "jit-reused"]
            .into_iter()
            .zip(results)
        {
            values.sort_unstable();
            print!("  {name} {} / {}", values[20], values[38]);
        }
        println!();
    }
}

#[cfg(not(all(windows, target_arch = "x86_64")))]
fn main() {
    eprintln!("Requires Windows x64.");
}

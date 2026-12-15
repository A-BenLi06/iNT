//! WSM's first execution boundary. The code image is immutable, data is separate.
mod arm;
mod darwin;
#[cfg(all(windows, target_arch = "x86_64"))]
mod jit;

pub use darwin::Darwin;

#[derive(Default, Clone, Debug, PartialEq, Eq)]
#[repr(C)]
pub struct Cpu {
    pub x: [u64; 31],
    pub sp: u64,
    pub pc: u64,
    pub nzcv: u32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Memory {
    base: u64,
    data: Vec<u8>,
}

impl Memory {
    pub fn new(base: u64, size: usize) -> Self {
        assert!(size == 0 || base.checked_add((size - 1) as u64).is_some());
        Self {
            base,
            data: vec![0; size],
        }
    }

    fn range(&self, addr: u64, len: usize) -> Option<std::ops::Range<usize>> {
        let start = usize::try_from(addr.checked_sub(self.base)?).ok()?;
        let end = start.checked_add(len)?;
        (end <= self.data.len()).then_some(start..end)
    }

    pub fn read(&self, addr: u64, len: usize) -> Option<&[u8]> {
        Some(&self.data[self.range(addr, len)?])
    }

    pub fn write(&mut self, addr: u64, bytes: &[u8]) -> bool {
        let Some(range) = self.range(addr, bytes.len()) else {
            return false;
        };
        self.data[range].copy_from_slice(bytes);
        true
    }
}

#[derive(Clone, Copy, Debug)]
pub enum Engine {
    Interpreter,
    #[cfg(all(windows, target_arch = "x86_64"))]
    Jit,
}

pub struct Machine {
    pub cpu: Cpu,
    pub kernel: Darwin,
    pub memory: Memory,
    text: Box<[u32]>,
    entry: u64,
    #[cfg(all(windows, target_arch = "x86_64"))]
    cache: std::collections::HashMap<u64, jit::Block>,
}

impl Machine {
    pub fn new(entry: u64, words: &[u32], memory: Memory) -> Result<Self, String> {
        let end = entry
            .checked_add(std::mem::size_of_val(words) as u64)
            .ok_or("code address overflow")?;
        if words.is_empty() || !entry.is_multiple_of(4) {
            return Err("expected nonempty, aligned A64 text".into());
        }
        if !memory.data.is_empty()
            && memory.base < end
            && (entry as u128) < memory.base as u128 + memory.data.len() as u128
        {
            return Err("code and data overlap".into());
        }
        Ok(Self {
            cpu: Cpu {
                pc: entry,
                ..Cpu::default()
            },
            kernel: Darwin::default(),
            memory,
            text: words.into(),
            entry,
            #[cfg(all(windows, target_arch = "x86_64"))]
            cache: Default::default(),
        })
    }

    /// Execute at most 'budget' guest instructions. None means the timeslice ended.
    pub fn run(&mut self, engine: Engine, mut budget: u64) -> Result<Option<i32>, String> {
        while budget != 0 {
            let pc = self.cpu.pc;
            let words = pc
                .checked_sub(self.entry)
                .filter(|n| n % 4 == 0)
                .and_then(|n| usize::try_from(n / 4).ok())
                .and_then(|index| self.text.get(index..))
                .filter(|s| !s.is_empty())
                .ok_or_else(|| format!("invalid instruction fetch at {pc:#x}"))?;
            let svc = match engine {
                Engine::Interpreter => {
                    let op = arm::decode(words[0]).ok_or_else(|| unsupported(pc, words[0]))?;
                    budget -= 1;
                    arm::step(&mut self.cpu, &mut self.memory, op)?
                }
                #[cfg(all(windows, target_arch = "x86_64"))]
                Engine::Jit => {
                    use std::collections::hash_map::Entry;
                    // No links between blocks yet. Evict only between calls.
                    if self.cache.len() >= 4096 && !self.cache.contains_key(&pc) {
                        self.cache.clear();
                    }
                    let block = match self.cache.entry(pc) {
                        Entry::Occupied(slot) => slot.into_mut(),
                        Entry::Vacant(slot) => slot.insert(jit::Block::new(pc, words)?),
                    };
                    if block.len > budget {
                        // No branch or SVC before the final operation of a block.
                        // Avoid compiling a new prefix each time a slice ends.
                        for &word in &words[..budget as usize] {
                            let op = arm::decode(word).expect("decoded block prefix");
                            arm::step(&mut self.cpu, &mut self.memory, op)?;
                        }
                        return Ok(None);
                    } else {
                        block.run(&mut self.cpu, &mut self.memory, &mut budget, words)?
                    }
                }
            };
            if let Some(imm) = svc
                && let Some(exit) = self.kernel.svc(&mut self.cpu, &mut self.memory, imm)?
            {
                return Ok(Some(exit));
            }
        }
        Ok(None)
    }
}

fn unsupported(pc: u64, word: u32) -> String {
    format!("unsupported A64 instruction {word:#010x} at {pc:#x}")
}

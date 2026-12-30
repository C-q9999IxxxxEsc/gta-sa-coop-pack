use alloc::vec::Vec;

/// A hash table with numbers as keys.
pub struct Map<T> {
    /// At least a quarter is free. The number of slots is a power of two.
    slots: Vec<Option<(u32, T)>>,
    len: usize,
}

impl<T: Copy> Map<T> {
    /// None without memory, like everything that grows here.
    pub fn new() -> Option<Map<T>> {
        Some(Map { slots: empty(1 << 10)?, len: 0 })
    }

    /// The slot with this key, or the one where it would go.
    fn slot(&self, key: u32) -> usize {
        let mask = self.slots.len() - 1;
        let hash = key.wrapping_mul(0x9E37_79B9);
        let mut i = (hash ^ (hash >> 15)) as usize & mask;
        while self.slots[i].is_some_and(|(other, _)| other != key) {
            i = (i + 1) & mask;
        }
        i
    }

    pub fn get(&self, key: u32) -> Option<T> {
        self.slots[self.slot(key)].map(|(_, value)| value)
    }

    pub fn insert(&mut self, key: u32, value: T) -> Option<()> {
        if self.len * 4 >= self.slots.len() * 3 {
            let larger = empty(self.slots.len() * 2)?;
            let old = core::mem::replace(&mut self.slots, larger);
            for entry in old.into_iter().flatten() {
                let slot = self.slot(entry.0);
                self.slots[slot] = Some(entry);
            }
        }
        let slot = self.slot(key);
        self.len += usize::from(self.slots[slot].is_none());
        self.slots[slot] = Some((key, value));
        Some(())
    }
}

fn empty<T: Copy>(len: usize) -> Option<Vec<Option<(u32, T)>>> {
    let mut slots = Vec::new();
    slots.try_reserve_exact(len).ok()?;
    slots.resize(len, None);
    Some(slots)
}

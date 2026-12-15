use std::cell::UnsafeCell;
use std::sync::atomic::{AtomicU8, Ordering};

const INDEX_MASK: u8 = 0b11;
const DIRTY_BIT: u8 = 0b100;

#[repr(align(64))]
struct CachePadded<T>(T);

/// Zero-dependency, wait-free triple buffer for latest-value atomic snapshot swaps
/// (inspired by the `triple_buffer` crate).
///
/// Single producer writes via `write()` / `update()`; single consumer reads via
/// `latest()` / `with_latest()`. The three slots are always partitioned among
/// `{producer, shared, consumer}` so neither side ever blocks or allocates.
pub struct TripleBuffer<T> {
    slots: [UnsafeCell<T>; 3],
    write_idx: CachePadded<AtomicU8>,
    shared: CachePadded<AtomicU8>,
    read_idx: CachePadded<AtomicU8>,
}

unsafe impl<T: Send> Send for TripleBuffer<T> {}
unsafe impl<T: Send> Sync for TripleBuffer<T> {}

impl<T> TripleBuffer<T> {
    /// Creates a new triple buffer initialized with three clones of `initial`.
    pub fn new(initial: T) -> Self
    where
        T: Clone,
    {
        Self {
            slots: [
                UnsafeCell::new(initial.clone()),
                UnsafeCell::new(initial.clone()),
                UnsafeCell::new(initial),
            ],
            write_idx: CachePadded(AtomicU8::new(0)),
            shared: CachePadded(AtomicU8::new(1)),
            read_idx: CachePadded(AtomicU8::new(2)),
        }
    }

    /// Producer: overwrites the private write slot with `value` and publishes it atomically.
    #[inline]
    pub fn write(&self, value: T) {
        let w = self.write_idx.0.load(Ordering::Relaxed);
        // SAFETY: `write_idx` is exclusively owned by the single producer.
        unsafe {
            *self.slots[w as usize].get() = value;
        }
        let prev = self.shared.0.swap(w | DIRTY_BIT, Ordering::AcqRel);
        self.write_idx.0.store(prev & INDEX_MASK, Ordering::Relaxed);
    }

    /// Producer: mutates the private write slot in place and publishes it atomically.
    #[inline]
    pub fn update<F: FnOnce(&mut T)>(&self, f: F) {
        let w = self.write_idx.0.load(Ordering::Relaxed);
        // SAFETY: `write_idx` is exclusively owned by the single producer.
        unsafe {
            f(&mut *self.slots[w as usize].get());
        }
        let prev = self.shared.0.swap(w | DIRTY_BIT, Ordering::AcqRel);
        self.write_idx.0.store(prev & INDEX_MASK, Ordering::Relaxed);
    }

    /// Consumer: checks for a newer published snapshot and swaps it in if present.
    /// Returns `true` if a fresh snapshot was acquired.
    #[inline]
    pub fn sync(&self) -> bool {
        if (self.shared.0.load(Ordering::Relaxed) & DIRTY_BIT) == 0 {
            return false;
        }
        let r = self.read_idx.0.load(Ordering::Relaxed);
        let prev = self.shared.0.swap(r, Ordering::AcqRel);
        self.read_idx.0.store(prev & INDEX_MASK, Ordering::Relaxed);
        true
    }

    /// Consumer: acquires the latest snapshot (if updated) and returns a copy.
    #[inline]
    pub fn latest(&self) -> T
    where
        T: Copy,
    {
        self.sync();
        let r = self.read_idx.0.load(Ordering::Relaxed);
        // SAFETY: `read_idx` is exclusively owned by the single consumer.
        unsafe { *self.slots[r as usize].get() }
    }

    /// Consumer: acquires the latest snapshot (if updated) and passes a reference to `f`.
    #[inline]
    pub fn with_latest<R>(&self, f: impl FnOnce(&T) -> R) -> R {
        self.sync();
        let r = self.read_idx.0.load(Ordering::Relaxed);
        // SAFETY: `read_idx` is exclusively owned by the single consumer.
        unsafe { f(&*self.slots[r as usize].get()) }
    }
}

impl<T: Default + Clone> Default for TripleBuffer<T> {
    fn default() -> Self {
        Self::new(T::default())
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;
    use std::thread;

    #[test]
    fn latest_value_overwrites_stale_snapshots() {
        let tb = TripleBuffer::new(10_u32);
        assert_eq!(tb.latest(), 10);
        assert!(!tb.sync());

        tb.write(20);
        tb.write(30);
        tb.write(40);
        assert_eq!(tb.latest(), 40);
        assert!(!tb.sync());
        assert_eq!(tb.latest(), 40);
    }

    #[test]
    fn in_place_update_and_with_latest() {
        let tb = TripleBuffer::new([0.0_f32; 4]);
        tb.update(|arr| {
            arr[0] = 1.5;
            arr[3] = -2.25;
        });
        let sum = tb.with_latest(|arr| arr[0] + arr[3]);
        assert!((sum - (-0.75)).abs() < 1e-6);
    }

    #[test]
    fn multithreaded_monotonic_snapshots() {
        let tb = Arc::new(TripleBuffer::new(0_usize));
        let prod = Arc::clone(&tb);
        let limit = 50_000_usize;

        let handle = thread::spawn(move || {
            for i in 1..=limit {
                prod.write(i);
            }
        });

        let mut last = 0_usize;
        while last < limit {
            let cur = tb.latest();
            assert!(cur >= last, "snapshot went backwards: cur={cur} < last={last}");
            last = cur;
        }
        handle.join().unwrap();
        assert_eq!(tb.latest(), limit);
    }
}

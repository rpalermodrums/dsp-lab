use std::cell::UnsafeCell;
use std::mem::MaybeUninit;
use std::sync::atomic::{AtomicUsize, Ordering};

#[repr(align(64))]
struct CachePadded<T>(T);

/// Zero-dependency, wait-free single-producer / single-consumer (SPSC) ring buffer.
///
/// Capacity `N` must be a power of two >= 2. Uses acquire/release atomics and
/// cache-line padded head/tail indices (inspired by `rtrb`) with zero heap allocations.
pub struct SpscRingBuffer<T, const N: usize> {
    write: CachePadded<AtomicUsize>,
    read: CachePadded<AtomicUsize>,
    slots: [UnsafeCell<MaybeUninit<T>>; N],
}

unsafe impl<T: Send, const N: usize> Send for SpscRingBuffer<T, N> {}
unsafe impl<T: Send, const N: usize> Sync for SpscRingBuffer<T, N> {}

impl<T, const N: usize> SpscRingBuffer<T, N> {
    const MASK: usize = N - 1;

    /// Creates an empty ring buffer with fixed capacity `N` (must be power of two >= 2).
    pub fn new() -> Self {
        assert!(
            N >= 2 && N.is_power_of_two(),
            "SpscRingBuffer capacity N must be a power of two >= 2"
        );
        Self {
            write: CachePadded(AtomicUsize::new(0)),
            read: CachePadded(AtomicUsize::new(0)),
            slots: std::array::from_fn(|_| UnsafeCell::new(MaybeUninit::uninit())),
        }
    }

    #[inline]
    pub const fn capacity(&self) -> usize {
        N
    }

    #[inline]
    pub fn len(&self) -> usize {
        let w = self.write.0.load(Ordering::Acquire);
        let r = self.read.0.load(Ordering::Acquire);
        w.wrapping_sub(r)
    }

    #[inline]
    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }

    #[inline]
    pub fn is_full(&self) -> bool {
        self.len() >= N
    }

    /// Wait-free push for the single producer. Returns `Err(value)` if full.
    #[inline]
    pub fn push(&self, value: T) -> Result<(), T> {
        let w = self.write.0.load(Ordering::Relaxed);
        let r = self.read.0.load(Ordering::Acquire);
        if w.wrapping_sub(r) >= N {
            return Err(value);
        }
        // SAFETY: Producer exclusively owns slot `w & MASK` while `w - r < N`.
        unsafe {
            (*self.slots[w & Self::MASK].get()).write(value);
        }
        self.write.0.store(w.wrapping_add(1), Ordering::Release);
        Ok(())
    }

    /// Wait-free pop for the single consumer. Returns `None` if empty.
    #[inline]
    pub fn pop(&self) -> Option<T> {
        let r = self.read.0.load(Ordering::Relaxed);
        let w = self.write.0.load(Ordering::Acquire);
        if w == r {
            return None;
        }
        // SAFETY: Consumer exclusively reads slot `r & MASK` after seeing `w != r` with Acquire.
        let value = unsafe { (*self.slots[r & Self::MASK].get()).assume_init_read() };
        self.read.0.store(r.wrapping_add(1), Ordering::Release);
        Some(value)
    }

    /// Pushes as many items from `src` as fit, returning the number pushed.
    #[inline]
    pub fn push_slice(&self, src: &[T]) -> usize
    where
        T: Copy,
    {
        let mut w = self.write.0.load(Ordering::Relaxed);
        let r = self.read.0.load(Ordering::Acquire);
        let avail = N - w.wrapping_sub(r);
        let count = src.len().min(avail);
        for &item in &src[..count] {
            unsafe {
                (*self.slots[w & Self::MASK].get()).write(item);
            }
            w = w.wrapping_add(1);
        }
        if count > 0 {
            self.write.0.store(w, Ordering::Release);
        }
        count
    }

    /// Pops up to `dst.len()` items into `dst`, returning the number popped.
    #[inline]
    pub fn pop_slice(&self, dst: &mut [T]) -> usize
    where
        T: Copy,
    {
        let mut r = self.read.0.load(Ordering::Relaxed);
        let w = self.write.0.load(Ordering::Acquire);
        let avail = w.wrapping_sub(r);
        let count = dst.len().min(avail);
        for slot in &mut dst[..count] {
            *slot = unsafe { (*self.slots[r & Self::MASK].get()).assume_init_read() };
            r = r.wrapping_add(1);
        }
        if count > 0 {
            self.read.0.store(r, Ordering::Release);
        }
        count
    }
}

impl<T, const N: usize> Default for SpscRingBuffer<T, N> {
    fn default() -> Self {
        Self::new()
    }
}

impl<T, const N: usize> Drop for SpscRingBuffer<T, N> {
    fn drop(&mut self) {
        let mut r = *self.read.0.get_mut();
        let w = *self.write.0.get_mut();
        while r != w {
            // SAFETY: Every slot in `[r, w)` was initialized by `push` and not yet popped.
            unsafe {
                (*self.slots[r & Self::MASK].get()).assume_init_drop();
            }
            r = r.wrapping_add(1);
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;
    use std::thread;

    #[test]
    fn fifo_wraparound_and_full_empty() {
        let rb: SpscRingBuffer<u32, 4> = SpscRingBuffer::new();
        assert_eq!(rb.capacity(), 4);
        assert!(rb.is_empty());
        assert!(!rb.is_full());

        for i in 0..4 {
            assert_eq!(rb.push(i), Ok(()));
        }
        assert!(rb.is_full());
        assert_eq!(rb.push(99), Err(99));

        assert_eq!(rb.pop(), Some(0));
        assert_eq!(rb.pop(), Some(1));
        assert_eq!(rb.len(), 2);

        assert_eq!(rb.push(4), Ok(()));
        assert_eq!(rb.push(5), Ok(()));
        assert!(rb.is_full());

        for expected in [2, 3, 4, 5] {
            assert_eq!(rb.pop(), Some(expected));
        }
        assert!(rb.is_empty());
        assert_eq!(rb.pop(), None);
    }

    #[test]
    fn slice_push_and_pop() {
        let rb: SpscRingBuffer<f32, 8> = SpscRingBuffer::new();
        let input = [1.0_f32, 2.0, 3.0, 4.0, 5.0, 6.0];
        assert_eq!(rb.push_slice(&input), 6);
        assert_eq!(rb.push_slice(&input), 2);
        assert!(rb.is_full());

        let mut out = [0.0_f32; 5];
        assert_eq!(rb.pop_slice(&mut out), 5);
        assert_eq!(out, [1.0, 2.0, 3.0, 4.0, 5.0]);

        let mut rest = [0.0_f32; 5];
        assert_eq!(rb.pop_slice(&mut rest), 3);
        assert_eq!(&rest[..3], &[6.0, 1.0, 2.0]);
        assert!(rb.is_empty());
    }

    #[test]
    fn multithreaded_spsc_ordering() {
        let rb = Arc::new(SpscRingBuffer::<usize, 64>::new());
        let prod = Arc::clone(&rb);
        let total = 20_000;

        let handle = thread::spawn(move || {
            for i in 0..total {
                while prod.push(i).is_err() {
                    thread::yield_now();
                }
            }
        });

        let mut received = 0;
        while received < total {
            if let Some(v) = rb.pop() {
                assert_eq!(v, received);
                received += 1;
            } else {
                thread::yield_now();
            }
        }
        handle.join().unwrap();
        assert!(rb.is_empty());
    }
}

#[derive(Clone, Debug, Default)]
pub struct FractionalDelayLine {
    sample_rate: f64,
    buffer: Vec<f32>,
    mask: usize,
    write_index: usize,
}

impl FractionalDelayLine {
    pub fn prepare(&mut self, sample_rate: f64, max_delay_seconds: f32) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        let min_samples = (self.sample_rate * max_delay_seconds.max(0.01) as f64).ceil() as usize + 4;
        let capacity = min_samples.next_power_of_two();
        self.buffer.clear();
        self.buffer.resize(capacity, 0.0);
        self.mask = capacity - 1;
        self.write_index = 0;
    }

    pub fn reset(&mut self) {
        self.buffer.fill(0.0);
        self.write_index = 0;
    }

    #[inline]
    pub fn push(&mut self, sample: f32) {
        if self.buffer.is_empty() {
            return;
        }
        self.buffer[self.write_index] = sample;
        self.write_index = (self.write_index + 1) & self.mask;
    }

    #[inline]
    pub fn read_samples(&self, delay_samples: f32) -> f32 {
        if self.buffer.is_empty() {
            return 0.0;
        }
        let max_delay = (self.buffer.len() - 2) as f32;
        let clamped = delay_samples.clamp(0.0, max_delay);

        let read_pos = self.write_index as f32 - 1.0 - clamped;
        let floor_pos = read_pos.floor();
        let frac = read_pos - floor_pos;

        let idx0 = (floor_pos as isize as usize) & self.mask;
        let idx1 = (idx0 + 1) & self.mask;

        self.buffer[idx0] + frac * (self.buffer[idx1] - self.buffer[idx0])
    }

    #[inline]
    pub fn read_seconds(&self, delay_seconds: f32) -> f32 {
        self.read_samples(delay_seconds * self.sample_rate as f32)
    }
}

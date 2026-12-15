#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum ModSource {
    Env = 0,
    Lfo = 1,
    Velocity = 2,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum ModDest {
    Cutoff = 0,
    Resonance = 1,
    Drive = 2,
    Gain = 3,
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct ModRoute {
    pub source: ModSource,
    pub dest: ModDest,
    pub depth: f32,
    pub active: bool,
}

impl Default for ModRoute {
    fn default() -> Self {
        Self {
            source: ModSource::Env,
            dest: ModDest::Cutoff,
            depth: 0.0,
            active: false,
        }
    }
}

/// Zero-allocation fixed-capacity modulation matrix (Surge XT FixedMatrix inspired).
#[derive(Clone, Debug)]
pub struct FixedModMatrix<const MAX_ROUTES: usize = 8> {
    routes: [ModRoute; MAX_ROUTES],
}

impl<const MAX_ROUTES: usize> Default for FixedModMatrix<MAX_ROUTES> {
    fn default() -> Self {
        Self::new()
    }
}

impl<const MAX_ROUTES: usize> FixedModMatrix<MAX_ROUTES> {
    pub const fn new() -> Self {
        Self {
            routes: [ModRoute {
                source: ModSource::Env,
                dest: ModDest::Cutoff,
                depth: 0.0,
                active: false,
            }; MAX_ROUTES],
        }
    }

    #[inline]
    pub fn set_slot(&mut self, index: usize, source: ModSource, dest: ModDest, depth: f32) -> bool {
        if index >= MAX_ROUTES {
            return false;
        }
        self.routes[index] = ModRoute {
            source,
            dest,
            depth: depth.clamp(-1.0, 1.0),
            active: true,
        };
        true
    }

    #[inline]
    pub fn clear_slot(&mut self, index: usize) {
        if index < MAX_ROUTES {
            self.routes[index].active = false;
            self.routes[index].depth = 0.0;
        }
    }

    #[inline]
    pub fn clear(&mut self) {
        for r in &mut self.routes {
            r.active = false;
            r.depth = 0.0;
        }
    }

    #[inline]
    pub fn slot(&self, index: usize) -> Option<ModRoute> {
        self.routes.get(index).copied()
    }

    #[inline]
    pub fn evaluate_dest(&self, dest: ModDest, env: f32, lfo: f32, velocity: f32) -> f32 {
        let mut sum = 0.0_f32;
        for r in &self.routes {
            if r.active && r.dest == dest {
                let src_val = match r.source {
                    ModSource::Env => env,
                    ModSource::Lfo => lfo,
                    ModSource::Velocity => velocity,
                };
                sum += src_val * r.depth;
            }
        }
        sum
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn mod_matrix_bipolar_accumulation_and_clear() {
        let mut m: FixedModMatrix<8> = FixedModMatrix::new();
        assert!(m.set_slot(0, ModSource::Env, ModDest::Cutoff, 0.5));
        assert!(m.set_slot(1, ModSource::Lfo, ModDest::Cutoff, -0.25));
        assert!(m.set_slot(2, ModSource::Velocity, ModDest::Gain, 1.5)); // clamped to 1.0
        assert!(!m.set_slot(8, ModSource::Env, ModDest::Drive, 0.5)); // out of bounds

        let cutoff_mod = m.evaluate_dest(ModDest::Cutoff, 0.8, 0.4, 0.9);
        assert!((cutoff_mod - (0.8 * 0.5 - 0.4 * 0.25)).abs() < 1e-6);

        let gain_mod = m.evaluate_dest(ModDest::Gain, 0.8, 0.4, 0.9);
        assert!((gain_mod - 0.9).abs() < 1e-6);

        assert_eq!(m.evaluate_dest(ModDest::Drive, 0.8, 0.4, 0.9), 0.0);

        m.clear();
        assert_eq!(m.evaluate_dest(ModDest::Cutoff, 0.8, 0.4, 0.9), 0.0);
        assert_eq!(m.evaluate_dest(ModDest::Gain, 0.8, 0.4, 0.9), 0.0);
    }
}

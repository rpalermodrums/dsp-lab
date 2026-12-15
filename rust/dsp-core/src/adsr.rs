#[derive(Clone, Copy, Debug, PartialEq, Eq)]
enum Stage {
    Idle,
    Attack,
    Decay,
    Sustain,
    Release,
}

#[derive(Clone, Debug)]
pub struct AdsrEnvelope {
    sample_rate: f64,
    attack_sec: f32,
    decay_sec: f32,
    sustain_level: f32,
    release_sec: f32,
    attack_rate: f32,
    decay_rate: f32,
    release_rate: f32,
    stage: Stage,
    level: f32,
}

impl Default for AdsrEnvelope {
    fn default() -> Self {
        let mut e = Self {
            sample_rate: 48_000.0,
            attack_sec: 0.01,
            decay_sec: 0.15,
            sustain_level: 0.7,
            release_sec: 0.25,
            attack_rate: 0.002,
            decay_rate: 0.0001,
            release_rate: 0.0001,
            stage: Stage::Idle,
            level: 0.0,
        };
        e.recalc_rates();
        e
    }
}

impl AdsrEnvelope {
    pub fn prepare(&mut self, sample_rate: f64) {
        self.sample_rate = if sample_rate > 0.0 { sample_rate } else { 48_000.0 };
        self.recalc_rates();
    }

    pub fn reset(&mut self) {
        self.stage = Stage::Idle;
        self.level = 0.0;
    }

    pub fn set_params(&mut self, attack_sec: f32, decay_sec: f32, sustain_level: f32, release_sec: f32) {
        self.attack_sec = attack_sec.max(0.001);
        self.decay_sec = decay_sec.max(0.001);
        self.sustain_level = sustain_level.clamp(0.0, 1.0);
        self.release_sec = release_sec.max(0.002);
        self.recalc_rates();
    }

    pub fn note_on(&mut self) {
        self.stage = Stage::Attack;
    }

    pub fn note_off(&mut self) {
        if self.stage != Stage::Idle {
            self.stage = Stage::Release;
            self.release_rate = self.level / (self.release_sec * self.sample_rate as f32);
            if self.release_rate <= 0.0 {
                self.level = 0.0;
                self.stage = Stage::Idle;
            }
        }
    }

    #[inline]
    pub fn is_active(&self) -> bool {
        self.stage != Stage::Idle
    }

    #[inline]
    pub fn is_releasing(&self) -> bool {
        self.stage == Stage::Release
    }

    #[inline]
    pub fn level(&self) -> f32 {
        self.level
    }

    #[inline]
    pub fn next(&mut self) -> f32 {
        match self.stage {
            Stage::Idle => 0.0,
            Stage::Attack => {
                self.level += self.attack_rate;
                if self.level >= 1.0 {
                    self.level = 1.0;
                    self.stage = Stage::Decay;
                }
                self.level
            }
            Stage::Decay => {
                self.level -= self.decay_rate;
                if self.level <= self.sustain_level {
                    self.level = self.sustain_level;
                    self.stage = Stage::Sustain;
                }
                self.level
            }
            Stage::Sustain => {
                self.level = self.sustain_level;
                self.level
            }
            Stage::Release => {
                self.level -= self.release_rate;
                if self.level <= 0.0 {
                    self.level = 0.0;
                    self.stage = Stage::Idle;
                }
                self.level
            }
        }
    }

    fn recalc_rates(&mut self) {
        self.attack_rate = 1.0 / (self.attack_sec * self.sample_rate as f32);
        self.decay_rate = (1.0 - self.sustain_level) / (self.decay_sec * self.sample_rate as f32);
    }
}

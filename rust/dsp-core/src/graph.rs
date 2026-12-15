use crate::ladder_filter::LadderFilter;
use crate::stft::StftProcessor;
use crate::svf::TptSvf;
use crate::wdf_clipper::WdfDiodeClipper;

/// Composable zero-dependency mono audio processing node.
pub trait DspNode {
    fn prepare(&mut self, sr: f64);
    fn reset(&mut self);
    fn process_block(&mut self, buf: &mut [f32]);
}

/// Zero-cost static series combinator: processes `first`, then `second` in place.
#[derive(Clone, Debug, Default)]
pub struct Series<A, B> {
    pub first: A,
    pub second: B,
}

impl<A, B> Series<A, B> {
    pub fn new(first: A, second: B) -> Self {
        Self { first, second }
    }
}

impl<A: DspNode, B: DspNode> DspNode for Series<A, B> {
    #[inline]
    fn prepare(&mut self, sr: f64) {
        self.first.prepare(sr);
        self.second.prepare(sr);
    }

    #[inline]
    fn reset(&mut self) {
        self.first.reset();
        self.second.reset();
    }

    #[inline]
    fn process_block(&mut self, buf: &mut [f32]) {
        self.first.process_block(buf);
        self.second.process_block(buf);
    }
}

/// Dynamic effects chain (`Vec<Box<dyn DspNode + Send>>`) supporting runtime insertion,
/// removal, and reordering.
#[derive(Default)]
pub struct FxChain {
    nodes: Vec<Box<dyn DspNode + Send>>,
    sample_rate: f64,
}

impl FxChain {
    pub fn new() -> Self {
        Self {
            nodes: Vec::new(),
            sample_rate: 48_000.0,
        }
    }

    pub fn push(&mut self, mut node: Box<dyn DspNode + Send>) {
        if self.sample_rate > 0.0 {
            node.prepare(self.sample_rate);
        }
        self.nodes.push(node);
    }

    pub fn push_node<N: DspNode + Send + 'static>(&mut self, node: N) {
        self.push(Box::new(node));
    }

    pub fn swap(&mut self, a: usize, b: usize) {
        self.nodes.swap(a, b);
    }

    pub fn move_node(&mut self, from: usize, to: usize) {
        if from < self.nodes.len() && to < self.nodes.len() && from != to {
            let node = self.nodes.remove(from);
            self.nodes.insert(to, node);
        }
    }

    pub fn remove(&mut self, index: usize) -> Box<dyn DspNode + Send> {
        self.nodes.remove(index)
    }

    pub fn clear(&mut self) {
        self.nodes.clear();
    }

    pub fn len(&self) -> usize {
        self.nodes.len()
    }

    pub fn is_empty(&self) -> bool {
        self.nodes.is_empty()
    }
}

impl DspNode for FxChain {
    fn prepare(&mut self, sr: f64) {
        self.sample_rate = if sr > 0.0 { sr } else { 48_000.0 };
        for node in &mut self.nodes {
            node.prepare(self.sample_rate);
        }
    }

    fn reset(&mut self) {
        for node in &mut self.nodes {
            node.reset();
        }
    }

    fn process_block(&mut self, buf: &mut [f32]) {
        for node in &mut self.nodes {
            node.process_block(buf);
        }
    }
}

impl DspNode for TptSvf {
    #[inline]
    fn prepare(&mut self, sr: f64) {
        TptSvf::prepare(self, sr);
    }

    #[inline]
    fn reset(&mut self) {
        TptSvf::reset(self);
    }

    #[inline]
    fn process_block(&mut self, buf: &mut [f32]) {
        for s in buf.iter_mut() {
            *s = self.process_sample(*s);
        }
    }
}

impl DspNode for LadderFilter {
    #[inline]
    fn prepare(&mut self, sr: f64) {
        LadderFilter::prepare(self, sr);
    }

    #[inline]
    fn reset(&mut self) {
        LadderFilter::reset(self);
    }

    #[inline]
    fn process_block(&mut self, buf: &mut [f32]) {
        for s in buf.iter_mut() {
            *s = self.process_sample(*s);
        }
    }
}

impl DspNode for WdfDiodeClipper {
    #[inline]
    fn prepare(&mut self, sr: f64) {
        WdfDiodeClipper::prepare(self, sr);
    }

    #[inline]
    fn reset(&mut self) {
        WdfDiodeClipper::reset(self);
    }

    #[inline]
    fn process_block(&mut self, buf: &mut [f32]) {
        for s in buf.iter_mut() {
            *s = self.process_sample(*s);
        }
    }
}

impl DspNode for StftProcessor {
    #[inline]
    fn prepare(&mut self, _sr: f64) {
        StftProcessor::reset(self);
    }

    #[inline]
    fn reset(&mut self) {
        StftProcessor::reset(self);
    }

    #[inline]
    fn process_block(&mut self, buf: &mut [f32]) {
        StftProcessor::process_block(self, buf);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::stft::SpectralMode;
    use crate::svf::SvfMode;
    use std::f32::consts::TAU;

    #[test]
    fn series_matches_sequential_processing_exactly() {
        let mut svf = TptSvf::default();
        svf.set_mode(SvfMode::Lowpass);
        svf.set_params(1500.0, 1.2);
        let mut wdf = WdfDiodeClipper::new();
        wdf.set_drive(6.0);
        wdf.set_cutoff(5000.0);

        let mut series = Series::new(svf.clone(), wdf.clone());
        series.prepare(48_000.0);
        svf.prepare(48_000.0);
        wdf.prepare(48_000.0);

        let input: Vec<f32> = (0..512)
            .map(|i| (TAU * 330.0 * i as f32 / 48_000.0).sin() * 0.8)
            .collect();
        let mut buf_series = input.clone();
        let mut buf_manual = input;

        series.process_block(&mut buf_series);
        for s in &mut buf_manual {
            *s = wdf.process_sample(svf.process_sample(*s));
        }

        for (a, b) in buf_series.iter().zip(buf_manual.iter()) {
            assert_eq!(a.to_bits(), b.to_bits());
        }
    }

    #[test]
    fn fx_chain_reordering_changes_nonlinear_output() {
        let mut svf = TptSvf::default();
        svf.set_mode(SvfMode::Lowpass);
        svf.set_params(600.0, 1.0);

        let mut wdf = WdfDiodeClipper::new();
        wdf.set_drive(10.0);
        wdf.set_cutoff(8000.0);

        let mut chain = FxChain::new();
        chain.prepare(48_000.0);
        chain.push_node(svf);
        chain.push_node(wdf);
        assert_eq!(chain.len(), 2);

        let input: Vec<f32> = (0..512)
            .map(|i| (TAU * 220.0 * i as f32 / 48_000.0).sin() + 0.5 * (TAU * 2200.0 * i as f32 / 48_000.0).sin())
            .collect();

        // Filter -> Clipper
        let mut out_a = input.clone();
        chain.process_block(&mut out_a);

        // Swap to Clipper -> Filter
        chain.swap(0, 1);
        chain.reset();
        let mut out_b = input;
        chain.process_block(&mut out_b);

        let diff: f64 = out_a
            .iter()
            .zip(out_b.iter())
            .map(|(&a, &b)| {
                assert!(a.is_finite() && b.is_finite());
                let d = (a - b) as f64;
                d * d
            })
            .sum();
        assert!(
            diff > 1e-2,
            "expected filter->clipper and clipper->filter to differ, diff={diff}"
        );
    }

    #[test]
    fn fx_chain_supports_all_four_nodes() {
        let mut chain = FxChain::new();
        chain.prepare(48_000.0);

        let mut svf = TptSvf::default();
        svf.set_params(4000.0, 0.8);
        let mut ladder = LadderFilter::default();
        ladder.set_params(2500.0, 0.25);
        let mut wdf = WdfDiodeClipper::new();
        wdf.set_drive(3.0);
        let mut stft = StftProcessor::new();
        stft.set_mode(SpectralMode::Bypass);

        chain.push_node(svf);
        chain.push_node(ladder);
        chain.push_node(wdf);
        chain.push_node(stft);
        assert_eq!(chain.len(), 4);

        let mut buf: Vec<f32> = (0..1024)
            .map(|i| (TAU * 440.0 * i as f32 / 48_000.0).sin() * 0.6)
            .collect();
        chain.process_block(&mut buf);

        let energy: f64 = buf
            .iter()
            .map(|&x| {
                assert!(x.is_finite());
                (x as f64) * (x as f64)
            })
            .sum();
        assert!(energy > 0.1, "expected finite audible output through 4-node FxChain, energy={energy}");
    }
}

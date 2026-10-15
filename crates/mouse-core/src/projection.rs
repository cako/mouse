use bhtsne::tSNE;
use thiserror::Error;

#[derive(Error, Debug)]
pub enum ProjectionError {
    #[error("Insufficient samples for projection: found {0}, minimum required is 4")]
    InsufficientSamples(usize),
    #[error("Empty or inconsistent embedding dimension: sample {0} has dim {1}, expected {2}")]
    DimensionMismatch(usize, usize, usize),
    #[error("Perplexity {0} is too large for {1} samples (perplexity must be < {2})")]
    PerplexityTooHigh(f32, usize, usize),
    #[error("Calculation error during t-SNE projection: {0}")]
    CalculationError(String),
}

/// Options for computing 2D embeddings via Barnes-Hut / Fast Interpolation-based t-SNE (FIt-SNE).
#[derive(Debug, Clone)]
pub struct ProjectionOptions {
    /// t-SNE perplexity (roughly balancing attention between local and global aspects). Default: 30.0
    pub perplexity: f32,
    /// Number of optimization iterations. Default: 750
    pub epochs: usize,
    /// Whether to use spectral decomposition for initialization. Default: true
    pub use_spectral_init: bool,
}

impl Default for ProjectionOptions {
    fn default() -> Self {
        Self {
            perplexity: 30.0,
            epochs: 750,
            use_spectral_init: true,
        }
    }
}

/// Computes a 2D projection for high-dimensional vectors using native Rust `bhtsne`
/// with the FIt-SNE path (Fast Interpolation-based t-SNE) and spectral initialization.
pub fn fit_sne_2d(
    embeddings: &[Vec<f32>],
    options: Option<ProjectionOptions>,
) -> Result<Vec<(f32, f32)>, ProjectionError> {
    let n = embeddings.len();
    if n < 4 {
        return Err(ProjectionError::InsufficientSamples(n));
    }

    let dim = embeddings[0].len();
    if dim == 0 {
        return Err(ProjectionError::DimensionMismatch(0, 0, 1));
    }

    for (idx, vec) in embeddings.iter().enumerate() {
        if vec.len() != dim {
            return Err(ProjectionError::DimensionMismatch(idx, vec.len(), dim));
        }
    }

    let opts = options.unwrap_or_default();

    // In t-SNE, 3 * perplexity must be strictly less than n_samples
    let max_safe_perplexity = ((n as f32) / 3.0) - 1.0;
    let effective_perplexity = if opts.perplexity >= (n as f32 / 3.0) {
        if max_safe_perplexity < 1.0 {
            1.0
        } else {
            max_safe_perplexity
        }
    } else {
        opts.perplexity
    };

    let sample_slices: Vec<&[f32]> = embeddings.iter().map(|v| v.as_slice()).collect();

    let mut tsne = tSNE::<f32, &[f32], 2>::new(&sample_slices);
    tsne.perplexity(effective_perplexity)
        .epochs(opts.epochs);

    if opts.use_spectral_init && n >= 10 {
        tsne.spectral_init();
    }

    // Run Fast Interpolation-based t-SNE (FIt-SNE path) with Euclidean distance metric
    tsne.fit_sne(|a, b| {
        a.iter()
            .zip(b.iter())
            .map(|(x, y)| {
                let d = x - y;
                d * d
            })
            .sum::<f32>()
            .sqrt()
    });

    let flat_coords = tsne.embedding();
    if flat_coords.len() != n * 2 {
        return Err(ProjectionError::CalculationError(format!(
            "Expected {} coordinates, got {}",
            n * 2,
            flat_coords.len()
        )));
    }

    let mut points = Vec::with_capacity(n);
    for i in 0..n {
        points.push((flat_coords[2 * i], flat_coords[2 * i + 1]));
    }

    Ok(points)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_fit_sne_2d_basic() {
        // Create 20 synthetic 16-dimensional vectors
        let n = 20;
        let d = 16;
        let mut samples = Vec::new();
        for i in 0..n {
            let mut v = Vec::with_capacity(d);
            for j in 0..d {
                v.push(((i * d + j) as f32 * 0.1).sin());
            }
            samples.push(v);
        }

        let opts = ProjectionOptions {
            perplexity: 5.0,
            epochs: 50,
            use_spectral_init: true,
        };

        let result = fit_sne_2d(&samples, Some(opts));
        assert!(result.is_ok(), "FIt-SNE should succeed on synthetic vectors");
        let coords = result.unwrap();
        assert_eq!(coords.len(), n);
        for (x, y) in coords {
            assert!(x.is_finite(), "x coordinate must be finite");
            assert!(y.is_finite(), "y coordinate must be finite");
        }
    }

    #[test]
    fn test_fit_sne_2d_insufficient_samples() {
        let samples = vec![vec![1.0, 2.0], vec![3.0, 4.0]];
        let result = fit_sne_2d(&samples, None);
        assert!(matches!(result, Err(ProjectionError::InsufficientSamples(2))));
    }
}

use fastembed::{InitOptions, TextEmbedding};
use thiserror::Error;

#[derive(Debug, Error)]
pub enum LocalEmbeddingError {
    #[error("FastEmbed error: {0}")]
    FastEmbed(String),
}

pub struct LocalEmbeddingEngine {
    model: TextEmbedding,
}

impl LocalEmbeddingEngine {
    pub fn new() -> Result<Self, LocalEmbeddingError> {
        let model = TextEmbedding::try_new(InitOptions::default())
            .map_err(|e| LocalEmbeddingError::FastEmbed(format!("{e}")))?;
        Ok(Self { model })
    }

    pub fn embed_batch<S: AsRef<str> + Send + Sync>(
        &self,
        texts: Vec<S>,
        batch_size: Option<usize>,
    ) -> Result<Vec<Vec<f32>>, LocalEmbeddingError> {
        self.model
            .embed(texts, batch_size)
            .map_err(|e| LocalEmbeddingError::FastEmbed(format!("{e}")))
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn test_local_embedding_engine_embed_simple() {
        let engine = match LocalEmbeddingEngine::new() {
            Ok(e) => e,
            Err(e) => {
                eprintln!("Skipping test due to model download failure in test env: {e}");
                return;
            }
        };

        let texts = vec![
            "Seismic imaging using reverse time migration in anisotropic media",
            "Deep learning with convolutional neural networks for image segmentation",
        ];

        let embeddings = engine.embed_batch(texts, Some(32)).unwrap();
        assert_eq!(embeddings.len(), 2);
        assert_eq!(embeddings[0].len(), 384);
        assert_eq!(embeddings[1].len(), 384);
    }
}

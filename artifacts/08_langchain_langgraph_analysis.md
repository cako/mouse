# 08: LangChain / LangGraph Architectural Analysis

This document evaluates whether **LangChain** or **LangGraph** should be adopted in the Mouse architecture.

---

## 1. Executive Recommendation

> **Recommendation**: **Do NOT use LangChain or LangGraph in the Rust core engine.**
> Instead, implement a **Rust-native type-safe state machine** using standard Rust enums, `tokio` async pipelines, and `petgraph`.

---

## 2. Why Avoid LangChain / LangGraph in Rust?

### 2.1 The LangChain Problem
1. **Dynamic Python Heritage**: LangChain was designed around dynamic typing, string prompt templating, and layers of inheritance. Ports to Rust (such as `langchain-rust`) frequently fight Rust's borrow checker, use `Box<dyn Any>` and untyped hash maps, and are notoriously poorly maintained.
2. **Abstractions That Obscure**: In an AI-first research engine, you need precise control over prompt tokens, streaming deltas, function calls, and error backoff. LangChain hides these behind brittle abstractions.
3. **Massive-Context Orchestration**: Mouse's primary innovation is packing 10–50 complete LaTeX papers into Gemini's 1M–2M context window. This requires custom token budgeting and citation tracking, which generic LangChain chains make harder, not easier.

### 2.2 What LangGraph Actually Does
LangGraph's primary innovation is allowing **cyclic graphs** of agent steps (e.g. Agent Drafts -> Reviewer Critiques -> Loop until Satisfied).

In Rust, this does not require a heavy framework. A cyclic agent workflow in Rust is naturally expressed with:
```rust
pub enum AgentState {
    ExtractingMetadata { paper_id: String },
    FetchingArxivSource { arxiv_id: String },
    DecompilingMath { attempts: usize },
    SynthesizingAcrossPapers { query: String },
    Complete { result: ResearchSynthesis },
    Failed { error: String },
}

pub async fn run_agent_loop(mut state: AgentState) -> Result<ResearchSynthesis, Error> {
    loop {
        state = match state {
            AgentState::ExtractingMetadata { paper_id } => { /* ... */ }
            AgentState::DecompilingMath { attempts } if attempts < 3 => { /* ... */ }
            AgentState::Complete { result } => return Ok(result),
            AgentState::Failed { error } => return Err(error.into()),
            _ => break,
        };
    }
}
```
This is:
- **100% Type-Safe**: Compiler guarantees no missing state transitions.
- **Zero Overhead**: No runtime framework or heap allocations.
- **Easy to Debug**: Every state transition can be logged via standard `tracing`.

---

## 3. Alternative: Modern Lightweight Rust LLM Crates

If high-level LLM abstractions are desired in Rust, prefer:
- **`rig-core`**: A modern, modular Rust library for building LLM applications and agents with structured outputs and vector stores.
- **`genai`**: A lightweight multi-provider client (Gemini, Anthropic, OpenAI, Groq, Ollama) with zero bloat.
- **Direct `reqwest` + `serde`**: For total control over Gemini 2.0 streaming, system instructions, and multimodal image uploads.

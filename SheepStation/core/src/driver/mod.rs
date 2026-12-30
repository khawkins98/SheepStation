//! Shared guest-driving logic (#343).
//!
//! Pure decisions: an observation goes in, a target or a refusal comes out. Nothing here sends
//! input, talks RPC or knows about consent. MCP and the Python harness each keep their own
//! console, ownership checks and evidence, so a fault here cannot also vouch for its result.

pub mod lookup;
pub mod menu;
pub mod observe;

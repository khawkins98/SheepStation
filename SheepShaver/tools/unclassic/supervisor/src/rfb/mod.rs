//! RFB 003.008 terminator, uc.mux multiplexer, and $NS_UNCLASSIC_DIR/uc3 host server.

mod catalog;
mod codec;
mod server;
mod session;

#[cfg(test)]
mod tests;

pub use catalog::ApprovalDecision;
pub use server::{bind_uc3_listener, MuxSupervisor, SupervisorConfig};

pub(crate) const MAX_DIRTY_RECTS: usize = 64;
pub(crate) const MAX_RFB_BUF_BYTES: usize = 18 * 1024 * 1024;
pub(crate) const MAX_RFB_RECTS_PER_UPDATE: usize = 4096;
pub(crate) const MAX_AGGREGATE_FB_BYTES: usize = 128 * 1024 * 1024;
pub(crate) const MAX_CLIENT_IN_BYTES: usize = 256 * 1024;
pub(crate) const MAX_CLIENT_OUT_BYTES: usize = 20 * 1024 * 1024;
pub(crate) const MAX_TOTAL_OUT_BYTES: usize = 64 * 1024 * 1024;
pub(crate) const MAX_MUX_IN_BYTES: usize = 32 * 1024 * 1024;
pub(crate) const MAX_MUX_OUT_BYTES: usize = 32 * 1024 * 1024;
pub(crate) const MAX_CONTROL_REPLY_BYTES: usize = 4 * 1024 * 1024;
pub(crate) const MAX_CLIENTS: usize = crate::protocol::UC3_MAX_SESSIONS + 8;

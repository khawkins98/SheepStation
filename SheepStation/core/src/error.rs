//! Typed domain and Tauri IPC error definitions (#98 4D).
//!
//! Commands at the Tauri boundary return `Result<T, CommandError>` so the frontend can match on
//! structured `code` variants rather than scraping English error strings, while still preserving
//! exact diagnostic wording in `message` for user-facing error explanations and bug reports.

use std::fmt;

use serde::{Deserialize, Serialize};

#[derive(Debug, Clone, Copy, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "snake_case")]
pub enum CommandErrorCode {
    EmulatorUnavailable,
    Cancelled,
    MacromanUnencodable,
    AlreadyRunning,
    NotRunning,
    NotFound,
    NotMounted,
    Busy,
    StorageTransitionActive,
    OwnershipUncertain,
    PolicyRefused,
    PreflightFailed,
    InvalidInput,
    IoError,
    RpcError,
    Internal,
}

#[derive(Debug, Clone, PartialEq, Eq, Serialize, Deserialize)]
#[serde(rename_all = "camelCase")]
pub struct CommandError {
    pub code: CommandErrorCode,
    pub message: String,
}

impl CommandError {
    pub fn new(code: CommandErrorCode, message: impl Into<String>) -> Self {
        Self {
            code,
            message: message.into(),
        }
    }

    #[allow(dead_code)]
    pub fn invalid_input(message: impl Into<String>) -> Self {
        Self::new(CommandErrorCode::InvalidInput, message)
    }

    #[allow(dead_code)]
    pub fn not_found(message: impl Into<String>) -> Self {
        Self::new(CommandErrorCode::NotFound, message)
    }

    #[allow(dead_code)]
    pub fn policy_refused(message: impl Into<String>) -> Self {
        Self::new(CommandErrorCode::PolicyRefused, message)
    }

    #[allow(dead_code)]
    pub fn internal(message: impl Into<String>) -> Self {
        Self::new(CommandErrorCode::Internal, message)
    }

    /// Map legacy string errors produced by lower-level helpers into structured codes.
    /// Modules refactored onto typed domain errors construct `CommandError` directly via `From`.
    pub fn classify(message: impl Into<String>) -> Self {
        let message = message.into();
        let code = if message.contains("__SHEEP_CANCELLED__") {
            CommandErrorCode::Cancelled
        } else if message.contains("SheepShaver binary") {
            CommandErrorCode::EmulatorUnavailable
        } else if message.contains("cannot store in MacRoman") {
            CommandErrorCode::MacromanUnencodable
        } else if message.contains("Another storage transition is active") {
            CommandErrorCode::StorageTransitionActive
        } else if message.contains("ownership is uncertain") {
            CommandErrorCode::OwnershipUncertain
        } else if message.contains("is already running") || message.contains("already running") {
            CommandErrorCode::AlreadyRunning
        } else if message.contains("is not running") {
            CommandErrorCode::NotRunning
        } else if message.contains("not mounted") {
            CommandErrorCode::NotMounted
        } else if message.contains("busy") {
            CommandErrorCode::Busy
        } else if message.contains("preflight failed") {
            CommandErrorCode::PreflightFailed
        } else {
            CommandErrorCode::Internal
        };
        Self { code, message }
    }
}

impl fmt::Display for CommandError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.write_str(&self.message)
    }
}

impl std::error::Error for CommandError {}

impl From<String> for CommandError {
    fn from(message: String) -> Self {
        Self::classify(message)
    }
}

impl From<&str> for CommandError {
    fn from(message: &str) -> Self {
        Self::classify(message.to_string())
    }
}

impl From<std::io::Error> for CommandError {
    fn from(err: std::io::Error) -> Self {
        Self::new(CommandErrorCode::IoError, err.to_string())
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(dead_code)]
pub enum LaunchError {
    EmulatorUnavailable(String),
    AlreadyRunning(String),
    PolicyRefused(String),
    PreflightFailed(String),
    StorageTransitionActive(String),
    Io(String),
    Other(String),
}

impl fmt::Display for LaunchError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::EmulatorUnavailable(m)
            | Self::AlreadyRunning(m)
            | Self::PolicyRefused(m)
            | Self::PreflightFailed(m)
            | Self::StorageTransitionActive(m)
            | Self::Io(m)
            | Self::Other(m) => f.write_str(m),
        }
    }
}

impl From<LaunchError> for CommandError {
    fn from(err: LaunchError) -> Self {
        match err {
            LaunchError::EmulatorUnavailable(m) => Self::new(CommandErrorCode::EmulatorUnavailable, m),
            LaunchError::AlreadyRunning(m) => Self::new(CommandErrorCode::AlreadyRunning, m),
            LaunchError::PolicyRefused(m) => Self::new(CommandErrorCode::PolicyRefused, m),
            LaunchError::PreflightFailed(m) => Self::new(CommandErrorCode::PreflightFailed, m),
            LaunchError::StorageTransitionActive(m) => {
                Self::new(CommandErrorCode::StorageTransitionActive, m)
            }
            LaunchError::Io(m) => Self::new(CommandErrorCode::IoError, m),
            LaunchError::Other(m) => Self::classify(m),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(dead_code)]
pub enum VolumeOpError {
    Busy(String),
    NotMounted(String),
    StorageTransitionActive(String),
    OwnershipUncertain(String),
    MacromanUnencodable(String),
    PolicyRefused(String),
    InvalidInput(String),
    NotFound(String),
    Other(String),
}

impl VolumeOpError {
    pub fn classify(message: impl Into<String>) -> Self {
        let m = message.into();
        if m.contains("Another storage transition is active") {
            Self::StorageTransitionActive(m)
        } else if m.contains("ownership is uncertain") {
            Self::OwnershipUncertain(m)
        } else if m.contains("cannot store in MacRoman") {
            Self::MacromanUnencodable(m)
        } else if m.contains("not mounted") {
            Self::NotMounted(m)
        } else if m.contains("busy") {
            Self::Busy(m)
        } else {
            Self::Other(m)
        }
    }

    #[allow(dead_code)]
    pub fn is_busy(&self) -> bool {
        matches!(self, Self::Busy(_))
    }

    pub fn is_storage_transition_active(&self) -> bool {
        matches!(self, Self::StorageTransitionActive(_))
    }

    pub fn is_ownership_uncertain(&self) -> bool {
        matches!(self, Self::OwnershipUncertain(_))
    }

    #[allow(dead_code)]
    pub fn is_not_mounted(&self) -> bool {
        matches!(self, Self::NotMounted(_))
    }
}

impl fmt::Display for VolumeOpError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Busy(m)
            | Self::NotMounted(m)
            | Self::StorageTransitionActive(m)
            | Self::OwnershipUncertain(m)
            | Self::MacromanUnencodable(m)
            | Self::PolicyRefused(m)
            | Self::InvalidInput(m)
            | Self::NotFound(m)
            | Self::Other(m) => f.write_str(m),
        }
    }
}

impl From<VolumeOpError> for CommandError {
    fn from(err: VolumeOpError) -> Self {
        match err {
            VolumeOpError::Busy(m) => Self::new(CommandErrorCode::Busy, m),
            VolumeOpError::NotMounted(m) => Self::new(CommandErrorCode::NotMounted, m),
            VolumeOpError::StorageTransitionActive(m) => {
                Self::new(CommandErrorCode::StorageTransitionActive, m)
            }
            VolumeOpError::OwnershipUncertain(m) => {
                Self::new(CommandErrorCode::OwnershipUncertain, m)
            }
            VolumeOpError::MacromanUnencodable(m) => {
                Self::new(CommandErrorCode::MacromanUnencodable, m)
            }
            VolumeOpError::PolicyRefused(m) => Self::new(CommandErrorCode::PolicyRefused, m),
            VolumeOpError::InvalidInput(m) => Self::new(CommandErrorCode::InvalidInput, m),
            VolumeOpError::NotFound(m) => Self::new(CommandErrorCode::NotFound, m),
            VolumeOpError::Other(m) => Self::classify(m),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum RpcOpError {
    NotRunning(String),
    Busy(String),
    NotMounted(String),
    Rpc(String),
}

impl RpcOpError {
    pub fn classify(message: impl Into<String>) -> Self {
        let m = message.into();
        if m.contains("is not running") {
            Self::NotRunning(m)
        } else if m.contains("not mounted") {
            Self::NotMounted(m)
        } else if m.contains("busy") {
            Self::Busy(m)
        } else {
            Self::Rpc(m)
        }
    }

    pub fn is_busy(&self) -> bool {
        matches!(self, Self::Busy(_))
    }

    pub fn is_not_mounted(&self) -> bool {
        matches!(self, Self::NotMounted(_))
    }
}

impl fmt::Display for RpcOpError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::NotRunning(m) | Self::Busy(m) | Self::NotMounted(m) | Self::Rpc(m) => {
                f.write_str(m)
            }
        }
    }
}

impl From<RpcOpError> for CommandError {
    fn from(err: RpcOpError) -> Self {
        match err {
            RpcOpError::NotRunning(m) => Self::new(CommandErrorCode::NotRunning, m),
            RpcOpError::Busy(m) => Self::new(CommandErrorCode::Busy, m),
            RpcOpError::NotMounted(m) => Self::new(CommandErrorCode::NotMounted, m),
            RpcOpError::Rpc(m) => Self::new(CommandErrorCode::RpcError, m),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(dead_code)]
pub enum SnapshotOpError {
    Busy(String),
    PolicyRefused(String),
    PreflightFailed(String),
    Other(String),
}

impl fmt::Display for SnapshotOpError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Busy(m) | Self::PolicyRefused(m) | Self::PreflightFailed(m) | Self::Other(m) => {
                f.write_str(m)
            }
        }
    }
}

impl From<SnapshotOpError> for CommandError {
    fn from(err: SnapshotOpError) -> Self {
        match err {
            SnapshotOpError::Busy(m) => Self::new(CommandErrorCode::Busy, m),
            SnapshotOpError::PolicyRefused(m) => Self::new(CommandErrorCode::PolicyRefused, m),
            SnapshotOpError::PreflightFailed(m) => Self::new(CommandErrorCode::PreflightFailed, m),
            SnapshotOpError::Other(m) => Self::classify(m),
        }
    }
}

#[derive(Debug, Clone, PartialEq, Eq)]
#[allow(dead_code)]
pub enum StagingOpError {
    Cancelled(String),
    Busy(String),
    Other(String),
}

impl fmt::Display for StagingOpError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        match self {
            Self::Cancelled(m) | Self::Busy(m) | Self::Other(m) => f.write_str(m),
        }
    }
}

impl From<StagingOpError> for CommandError {
    fn from(err: StagingOpError) -> Self {
        match err {
            StagingOpError::Cancelled(m) => Self::new(CommandErrorCode::Cancelled, m),
            StagingOpError::Busy(m) => Self::new(CommandErrorCode::Busy, m),
            StagingOpError::Other(m) => Self::classify(m),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn command_error_serializes_structured_code_and_message() {
        let err = CommandError::new(CommandErrorCode::Cancelled, "__SHEEP_CANCELLED__");
        let json = serde_json::to_value(&err).unwrap();
        assert_eq!(json["code"], "cancelled");
        assert_eq!(json["message"], "__SHEEP_CANCELLED__");
    }

    #[test]
    fn domain_errors_convert_without_string_scraping() {
        let vol: CommandError = VolumeOpError::Busy("busy".into()).into();
        assert_eq!(vol.code, CommandErrorCode::Busy);
        let rpc: CommandError = RpcOpError::NotMounted("not mounted".into()).into();
        assert_eq!(rpc.code, CommandErrorCode::NotMounted);
        let launch: CommandError = LaunchError::EmulatorUnavailable("missing".into()).into();
        assert_eq!(launch.code, CommandErrorCode::EmulatorUnavailable);
        let stage: CommandError = StagingOpError::Cancelled("aborted".into()).into();
        assert_eq!(stage.code, CommandErrorCode::Cancelled);
    }
}

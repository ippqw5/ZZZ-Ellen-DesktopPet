"""Pluggable agent adapters for Ellen Desktop Pet."""

from .acp import AcpAdapter
from .base import AgentAdapter, Cancelled, Capabilities, LineProcess, codex_executable, dsh_command, windows_credential
from .codex import CodexAdapter

ADAPTER_TYPES = {
    "codex": CodexAdapter,
    "acp": AcpAdapter,
}

__all__ = [
    "ADAPTER_TYPES",
    "AcpAdapter",
    "AgentAdapter",
    "Cancelled",
    "Capabilities",
    "CodexAdapter",
    "LineProcess",
    "codex_executable",
    "dsh_command",
    "windows_credential",
]

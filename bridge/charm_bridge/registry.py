"""Agent registry: dial order, ids, and which Hermes gateway each one maps to.

URLs and keys are NOT invented here. Keys are read from env vars named in the
YAML (`key_env`), e.g. HERMES_KEY_MAIL, which live only in the root 0600
EnvironmentFile on the Pi.
"""
from __future__ import annotations

from dataclasses import dataclass

import yaml

# The charm's dial: exactly these 7, in this order (example). Extra agents may still be added through config (e.g. a break-glass agent);
# they are listed after the dial agents and the firmware ignores ids it does not know.
DIAL_ORDER = ["mail", "research", "coder", "home", "notes", "writer", "ops"]
ALLOWED_KINDS = {"hermes_gateway"}  # RT-05: never route charm traffic to LiteLLM etc.


@dataclass
class Agent:
    id: str
    name: str
    kind: str = "hermes_gateway"
    base_url: str = ""
    key_env: str = ""
    model: str = ""
    break_glass: bool = False   # any agent flagged break_glass: approvals always high risk + hold
    host_class: str = ""
    refused_reason: str = ""

    @property
    def configured(self) -> bool:
        return bool(self.base_url) and not self.refused_reason


class RegistryError(ValueError):
    pass


def load_registry(path: str) -> dict[str, Agent]:
    with open(path, "r", encoding="utf-8") as fh:
        data = yaml.safe_load(fh) or {}
    return parse_registry(data)


def parse_registry(data: dict) -> dict[str, Agent]:
    raw = data.get("agents")
    if not isinstance(raw, list):
        raise RegistryError("registry must have an 'agents' list")
    agents: dict[str, Agent] = {}
    for item in raw:
        if not isinstance(item, dict) or "id" not in item or "name" not in item:
            raise RegistryError(f"bad agent entry: {item!r}")
        a = Agent(
            id=str(item["id"]).strip().lower(),
            name=str(item["name"]).strip(),
            kind=str(item.get("kind", "hermes_gateway")),
            base_url=str(item.get("base_url") or "").rstrip("/"),
            key_env=str(item.get("key_env") or ""),
            model=str(item.get("model") or ""),
            break_glass=bool(item.get("break_glass", False)),
            host_class=str(item.get("host_class") or ""),
        )
        if a.id in agents:
            raise RegistryError(f"duplicate agent id {a.id}")
        if a.kind not in ALLOWED_KINDS:
            a.refused_reason = f"kind '{a.kind}' refused (only hermes_gateway)"
        if "litellm" in a.base_url.lower():
            a.refused_reason = "LiteLLM URL refused: charm must talk to a Hermes gateway"
        agents[a.id] = a
    missing = [x for x in DIAL_ORDER if x not in agents]
    if missing:
        raise RegistryError(f"registry missing dial agents: {missing}")
    # keep dial order stable, extras (if any) after
    ordered = {k: agents[k] for k in DIAL_ORDER}
    ordered.update({k: v for k, v in agents.items() if k not in ordered})
    return ordered

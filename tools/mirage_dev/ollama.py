"""Tiny Ollama client (localhost only, stdlib). Used by the game lane for VRAM management."""
from __future__ import annotations

import json
import urllib.request


def _req(cfg: dict, path: str, body: dict | None = None, timeout: int = 30):
    url = cfg["ollama"]["endpoint"].rstrip("/") + path
    data = json.dumps(body).encode() if body is not None else None
    req = urllib.request.Request(url, data=data, headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:  # noqa: S310 (localhost)
        return json.loads(r.read().decode("utf-8", "replace") or "{}")


def loaded(cfg: dict) -> list[dict]:
    """Models currently in memory: [{name, gb, vram_gb}]. Empty list if Ollama isn't running."""
    try:
        data = _req(cfg, "/api/ps", timeout=3)
    except Exception:  # noqa: BLE001
        return []
    out = []
    for m in data.get("models", []):
        out.append({"name": m["name"], "gb": round(m.get("size", 0) / 1e9, 1),
                    "vram_gb": round(m.get("size_vram", 0) / 1e9, 1)})
    return out


def unload(cfg: dict, name: str) -> None:
    _req(cfg, "/api/generate", {"model": name, "keep_alive": 0})


def load(cfg: dict, name: str) -> None:
    """An empty generate request loads the model and sets how long it stays resident."""
    _req(cfg, "/api/generate", {"model": name, "keep_alive": cfg["ollama"]["restore_keep_alive"]}, timeout=300)


def evict_heavy(cfg: dict) -> list[str]:
    """Unload models bigger than evict_above_gb. Returns names to restore later."""
    limit = cfg["ollama"]["evict_above_gb"]
    evicted = []
    for m in loaded(cfg):
        if max(m["gb"], m["vram_gb"]) > limit:
            unload(cfg, m["name"])
            evicted.append(m["name"])
    return evicted


def restore(cfg: dict, names: list[str]) -> None:
    for n in names:
        try:
            load(cfg, n)
        except Exception:  # noqa: BLE001
            pass  # best effort; a failed reload only costs a cold start later

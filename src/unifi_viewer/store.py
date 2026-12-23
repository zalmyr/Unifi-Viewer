"""Persisted Viewport adoption and identity state."""

from __future__ import annotations

import json
import os
import threading
import time
import uuid
from pathlib import Path
from typing import Any

from .constants import DEFAULT_STREAM_PORT, DEFAULT_STREAM_PROTOCOL, DEVICE_TYPE
from .identity import generate_mac, new_anonymous_id, normalize_mac


class Store:
    def __init__(self, state_dir: Path, *, mac: str | None = None) -> None:
        self.state_dir = state_dir
        self.state_dir.mkdir(parents=True, exist_ok=True)
        self.path = state_dir / "state.json"
        self.configure_path = state_dir / "configure.json"
        self._lock = threading.RLock()
        self.started_at = time.time()
        self.state: dict[str, Any] = {}
        self._load(mac)

    def _defaults(self, mac: str | None) -> dict[str, Any]:
        return {
            "mac": normalize_mac(mac) if mac else generate_mac(),
            "anonymous_id": new_anonymous_id(),
            "player_id": str(uuid.uuid4()),
            "username": "ubnt",
            "password": "ubnt",
            "credentials_rotated": False,
            "adopted": False,
            "hosts": [],
            "token": "",
            "protocol": "wss",
            "nvr": "UNKNOWN",
            "console_id": "",
            "nvr_fingerprint": "",
            "stream_port": DEFAULT_STREAM_PORT,
            "stream_protocol": DEFAULT_STREAM_PROTOCOL,
            "name": DEVICE_TYPE,
            "volume": 50,
            "last_update_id": "",
            "l3_adoption": False,
            "preferences": {},
        }

    def _load(self, mac: str | None) -> None:
        loaded = self._read_json(self.path)
        if isinstance(loaded, dict):
            base = self._defaults(mac)
            base.update(loaded)
            if mac:
                base["mac"] = normalize_mac(mac)
            self.state = base
        else:
            self.state = self._defaults(mac)
            self.save()

    def _read_json(self, path: Path) -> Any:
        if not path.is_file():
            return None
        try:
            text = path.read_text(encoding="utf-8").strip()
        except OSError:
            return None
        if not text:
            return None
        try:
            return json.loads(text)
        except json.JSONDecodeError:
            return None

    def save(self) -> None:
        with self._lock:
            tmp = self.path.with_suffix(".tmp")
            with open(tmp, "w", encoding="utf-8") as handle:
                handle.write(json.dumps(self.state, indent=2) + "\n")
                handle.flush()
                os.fsync(handle.fileno())
            os.chmod(tmp, 0o600)
            tmp.replace(self.path)
            dir_fd = os.open(self.state_dir, os.O_RDONLY)
            try:
                os.fsync(dir_fd)
            finally:
                os.close(dir_fd)

    @property
    def mac(self) -> str:
        return str(self.state["mac"])

    @property
    def adopted(self) -> bool:
        return bool(self.state.get("adopted"))

    @property
    def uptime(self) -> int:
        return max(0, int(time.time() - self.started_at))

    def credentials_ok(self, username: Any, password: Any) -> bool:
        if not isinstance(username, str) or not isinstance(password, str):
            return False
        stored_user = str(self.state.get("username") or "ubnt")
        stored_pass = str(self.state.get("password") or "ubnt")
        if not self.state.get("credentials_rotated"):
            return (username, password) in {("ubnt", "ubnt"), ("ui", "ui")}
        if username == stored_user and password == stored_pass:
            return True
        return username in {"ubnt", "ui"} and password == stored_pass

    def rotate_credentials(self, username: str, password: str) -> None:
        self.state["username"] = username
        self.state["password"] = password
        self.state["credentials_rotated"] = True
        self.save()

    def save_configure(self, body: dict[str, Any]) -> None:
        with open(self.configure_path, "w", encoding="utf-8") as handle:
            handle.write(json.dumps(body, indent=2) + "\n")
            handle.flush()
            os.fsync(handle.fileno())
        os.chmod(self.configure_path, 0o600)

    def load_configure(self) -> dict[str, Any]:
        data = self._read_json(self.configure_path)
        return data if isinstance(data, dict) else {}

    def factory_reset(self) -> None:
        mac = self.mac
        anonymous_id = self.state.get("anonymous_id")
        player_id = self.state.get("player_id")
        self.state = self._defaults(mac)
        self.state["anonymous_id"] = anonymous_id
        self.state["player_id"] = player_id
        if self.configure_path.exists():
            self.configure_path.unlink()
        self.save()

    def info(self) -> dict[str, Any]:
        from .constants import DEVICE_TYPE, FIRMWARE_VERSION, LINK_SPEED_MBPS, SOFTWARE_VERSION

        return {
            "mac": self.mac,
            "type": DEVICE_TYPE,
            "version": FIRMWARE_VERSION,
            "sw_version": SOFTWARE_VERSION,
            "uptime": self.uptime,
            "network": {"linkSpeedMbps": LINK_SPEED_MBPS},
        }

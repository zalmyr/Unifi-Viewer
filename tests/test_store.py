from pathlib import Path

from unifi_viewer.identity import ensure_certificate
from unifi_viewer.store import Store


def test_empty_state_file_is_recreated(tmp_path: Path):
    state_dir = tmp_path / "state"
    state_dir.mkdir()
    (state_dir / "state.json").write_text("", encoding="utf-8")
    store = Store(state_dir)
    assert store.mac
    assert store.adopted is False
    assert (state_dir / "state.json").read_text(encoding="utf-8").strip()


def test_empty_configure_file_is_ignored(tmp_path: Path):
    store = Store(tmp_path / "state")
    store.configure_path.write_text("", encoding="utf-8")
    assert store.load_configure() == {}


def test_empty_certificate_is_regenerated(tmp_path: Path):
    state_dir = tmp_path / "state"
    state_dir.mkdir()
    (state_dir / "device.crt").write_text("", encoding="utf-8")
    (state_dir / "device.key").write_text("", encoding="utf-8")
    cert_path, key_path = ensure_certificate(state_dir)
    assert b"BEGIN CERTIFICATE" in cert_path.read_bytes()
    assert b"BEGIN" in key_path.read_bytes()

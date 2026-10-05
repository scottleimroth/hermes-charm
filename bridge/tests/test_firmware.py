"""OTA firmware endpoints (bridge 1.1.0)."""
import hashlib
import json
import os

import httpx
import pytest

from charm_bridge.app import create_app
from charm_bridge.config import Settings
from charm_bridge.hermes import HermesClient
from charm_bridge.registry import load_registry
from charm_bridge.store import Store
from conftest import HERE, HOOK_KEY, MAC, charm_headers

IMG = bytes(range(256)) * 64          # 16 KiB fake image


def stage(d, version="1.1.1", data=IMG, over=None):
    m = {"project": "hermes_charm", "version": version, "size": len(data),
         "sha256": hashlib.sha256(data).hexdigest(), "notes": "test", "image": f"hermes-charm-v{version}-app.bin",
         "sig": "MEUCIQDfake"}
    m.update(over or {})
    (d / f"hermes-charm-v{version}-app.bin").write_bytes(data)
    (d / "manifest.json").write_text(json.dumps(m))
    return m


@pytest.fixture
async def fw(env, tmp_path, mock_hermes):
    d = tmp_path / "fw"
    d.mkdir()
    env = dict(env, CHARM_FIRMWARE_DIR=str(d))
    s = Settings.from_env(env)
    agents = load_registry(os.path.join(HERE, "agents.mock.yaml"))
    hermes = HermesClient(s.env, 5.0, transport=httpx.ASGITransport(app=mock_hermes))
    store = Store(s.db_path)
    app = create_app(s, agents, store=store, hermes=hermes, run_probes=False)
    client = httpx.AsyncClient(transport=httpx.ASGITransport(app=app), base_url="http://bridge")
    yield {"dir": d, "client": client}
    await client.aclose()
    await hermes.aclose()
    store.close()


async def test_nothing_staged_is_404(fw):
    r = await fw["client"].get("/v1/firmware/latest", headers=charm_headers())
    assert r.status_code == 404


@pytest.mark.parametrize("path", ["/v1/firmware/latest", "/v1/firmware/1.1.1.bin"])
async def test_firmware_needs_charm_auth(fw, path):
    stage(fw["dir"])
    c = fw["client"]
    assert (await c.get(path)).status_code == 401
    assert (await c.get(path, headers={"Authorization": f"Bearer {HOOK_KEY}", "X-Charm-Device": MAC})).status_code == 401
    assert (await c.get(path, headers=charm_headers(mac="11:22:33:44:55:66"))).status_code == 401


async def test_latest_and_download(fw):
    m = stage(fw["dir"])
    c = fw["client"]
    r = await c.get("/v1/firmware/latest", headers=charm_headers())
    assert r.status_code == 200 and r.json() == m
    r = await c.get("/v1/firmware/1.1.1.bin", headers=charm_headers())
    assert r.status_code == 200
    assert r.content == IMG
    assert r.headers["content-length"] == str(len(IMG))
    assert r.headers["content-type"] == "application/octet-stream"


@pytest.mark.parametrize("name", ["1.1.0.bin", "1.1.1", "..%2Fmanifest.json", "1.1.1.bin.bak",
                                  "hermes-charm-v1.1.1-app.bin", "%2e%2e%2f%2e%2e%2fetc%2fpasswd"])
async def test_only_the_staged_version_by_exact_name(fw, name):
    stage(fw["dir"])
    r = await fw["client"].get(f"/v1/firmware/{name}", headers=charm_headers())
    assert r.status_code == 404


async def test_size_or_sha_mismatch_not_offered(fw):
    d = fw["dir"]
    c = fw["client"]
    stage(d, over={"size": len(IMG) + 1})
    assert (await c.get("/v1/firmware/latest", headers=charm_headers())).status_code == 404
    stage(d, over={"sha256": "0" * 64})
    assert (await c.get("/v1/firmware/latest", headers=charm_headers())).status_code == 404
    assert (await c.get("/v1/firmware/1.1.1.bin", headers=charm_headers())).status_code == 404
    m = stage(d)   # fixed -> offered
    assert (await c.get("/v1/firmware/latest", headers=charm_headers())).json() == m
    img = d / "hermes-charm-v1.1.1-app.bin"
    img.write_bytes(IMG[:-1] + b"\x00")   # swapped after staging
    st = img.stat()
    os.utime(img, ns=(st.st_atime_ns, st.st_mtime_ns + 1_000_000_000))   # coarse FS clocks: make the change visible
    assert (await c.get("/v1/firmware/latest", headers=charm_headers())).status_code == 404


@pytest.mark.parametrize("over", [{"version": "../../x"}, {"image": "../inbox.sqlite3"}, {"project": "other"},
                                  {"size": 6 * 1024 * 1024}, {"sig": 5}])
async def test_bad_manifest_fields_not_offered(fw, over):
    stage(fw["dir"], over=over)
    assert (await fw["client"].get("/v1/firmware/latest", headers=charm_headers())).status_code == 404


async def test_symlinked_image_refused(fw, tmp_path):
    d = fw["dir"]
    m = stage(d)
    real = tmp_path / "elsewhere.bin"
    real.write_bytes(IMG)
    os.remove(d / m["image"])
    os.symlink(real, d / m["image"])
    assert (await fw["client"].get("/v1/firmware/latest", headers=charm_headers())).status_code == 404


async def test_download_rate_limited(fw):
    stage(fw["dir"])
    c = fw["client"]
    codes = [(await c.get("/v1/firmware/1.1.1.bin", headers=charm_headers())).status_code for _ in range(7)]
    assert codes[:6] == [200] * 6 and codes[6] == 429
    # the manifest check stays available
    assert (await c.get("/v1/firmware/latest", headers=charm_headers())).status_code == 200


async def test_healthz_version(fw):
    r = await fw["client"].get("/healthz")
    assert r.json()["version"] == "1.2.0"

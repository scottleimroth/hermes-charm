"""Guard the deploy artefacts against regressions of the PLAN-FINAL security gates."""
import os
import re

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def read(*p):
    return open(os.path.join(HERE, *p)).read()


def test_systemd_unit_gates():
    u = read("deploy", "charm-bridge.service")
    assert "MemoryMax=200M" in u
    assert "User=charmbridge" in u and "Group=charmbridge" in u
    assert "EnvironmentFile=/etc/charm-bridge/charm-bridge.env" in u
    assert "NoNewPrivileges=yes" in u and "ProtectSystem=strict" in u
    assert "synapse" not in u.lower().split("[service]")[1]


def test_install_script_sets_root_0600_env_and_touches_nothing_else():
    s = read("deploy", "install.sh")
    assert 'chmod 0600 "$ENVF"' in s and 'chown root:root "$ENVF"' in s
    for forbidden in ("caddy", "ufw ", "iptables", "nft ", "synapse", "mosquitto", "front-door", "frontdoor"):
        assert forbidden not in s.lower().replace("does not touch caddy, synapse", "")


def test_env_example_has_no_real_secrets():
    e = read("deploy", "charm-bridge.env.example")
    for line in e.splitlines():
        if line.startswith("HERMES_KEY_"):
            assert line.endswith("="), line
    assert re.search(r"CHARM_CLIENT_TOKEN=<generated", e)


def test_no_tts_or_audio_output_endpoints():
    """Speech-to-text in (1.2.0) is allowed; nothing ever produces audio."""
    app = read("charm_bridge", "app.py")
    assert "/tts" not in app and "speech_synth" not in app and "audio/" not in app
    assert '@app.post("/v1/stt")' in app


def test_stt_service_is_loopback_only_and_keeps_no_audio():
    u = read("deploy", "charm-stt.service")
    assert "IPAddressAllow=localhost" in u and "IPAddressDeny=any" in u
    assert "ProtectSystem=strict" in u and "PrivateTmp=yes" in u and "StateDirectory" not in u
    src = read("stt", "charm_stt.py")
    assert 'BIND = os.environ.get("CHARM_STT_BIND", "127.0.0.1")' in src
    assert "open(" not in src and "write(pcm" not in src


def test_install_requires_bridge_host_and_has_no_lan_default():
    s = read("deploy", "install.sh")
    assert "CHARM_BRIDGE_IP" in s and "--bridge-ip" in s
    assert 'BRIDGE_IP="${CHARM_BRIDGE_IP:-}"' in s
    assert "bridge host/IP unset" in s
    hook = read("deploy", "hermes-hook-example.sh")
    assert "CHARM_BRIDGE_URL:?" in hook
    assert ":-https://" not in hook and ":-http://" not in hook


"""Sign a staged Frame package using the existing release signing key."""

import argparse
import hashlib
import json
from pathlib import Path

from frame_release import CHANNELS, VERSION_RE, artifact, ed25519, paths

ROOT = Path(__file__).resolve().parents[1]


def sign(bundle, key, channel):
    release = json.loads((ROOT / "release.json").read_bytes())
    version = release["version"]
    if channel not in CHANNELS:
        raise ValueError("Select stable or beta")
    if bundle.name != artifact(channel, version) or not VERSION_RE.fullmatch(version):
        raise ValueError("Frame archive does not match release.json")
    path, signature = (bundle.parent / name for name in paths(channel))
    with bundle.open("rb") as source:
        digest = hashlib.file_digest(source, "sha256").hexdigest()
    path.write_text(
        json.dumps(
            dict(
                schema=1,
                **release,
                channel=channel,
                artifact=bundle.name,
                size=bundle.stat().st_size,
                sha256=digest,
            ),
            separators=(",", ":"),
        )
        + "\n"
    )
    ed25519(key, path, signature)
    ed25519(ROOT / "assets/update-public.pem", path, signature, verify=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--channel", choices=CHANNELS, required=True)
    parser.add_argument("--key", type=Path, required=True)
    parser.add_argument("bundle", type=Path)
    args = parser.parse_args()
    sign(args.bundle, args.key, args.channel)

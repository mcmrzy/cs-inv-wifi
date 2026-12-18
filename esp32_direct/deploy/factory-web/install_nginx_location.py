"""Idempotently add the Factory Web location to the existing IPv4 TLS vhost."""

from datetime import datetime, timezone
from pathlib import Path
import sys


START = "    # BEGIN CSERGY FACTORY WEB\n"
END = "    # END CSERGY FACTORY WEB\n"


def main():
    if len(sys.argv) != 3:
        raise SystemExit("usage: install_nginx_location.py NGINX_CONF LOCATION_CONF")
    config = Path(sys.argv[1])
    snippet = Path(sys.argv[2]).read_text(encoding="utf-8").strip()
    text = config.read_text(encoding="utf-8")
    block = START + "\n".join("    " + line if line else "" for line in snippet.splitlines()) + "\n" + END
    if START in text and END in text:
        before, rest = text.split(START, 1)
        _, after = rest.split(END, 1)
        updated = before + block + after
    else:
        server_name = "    server_name 101.43.90.25;\n"
        server_start = text.find(server_name)
        if server_start < 0:
            raise SystemExit("IPv4 TLS server block not found")
        next_server = text.find("\nserver {", server_start + len(server_name))
        server_end = len(text) if next_server < 0 else next_server
        anchor = "    location / {\n"
        anchor_at = text.find(anchor, server_start, server_end)
        if anchor_at < 0:
            raise SystemExit("IPv4 root location not found")
        updated = text[:anchor_at] + block + "\n" + text[anchor_at:]
    if updated == text:
        print("nginx location already current")
        return
    stamp = datetime.now(timezone.utc).strftime("%Y%m%dT%H%M%SZ")
    backup = config.with_name(f"{config.name}.factory-{stamp}.bak")
    backup.write_text(text, encoding="utf-8")
    # The production file is a read-only Docker bind mount. Replace-by-rename
    # would leave the running container attached to the old inode.
    config.write_text(updated, encoding="utf-8")
    print(f"nginx location installed; backup {backup}")


if __name__ == "__main__":
    main()

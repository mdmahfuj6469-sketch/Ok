#!/usr/bin/env python3
"""Print the first downloadable archive URL of a GitHub project's latest release.

usage: pick_asset.py <owner/repo>
       prints an empty line when nothing suitable is found
"""
import json
import sys
import urllib.request

EXTS = (".zip", ".tar.gz", ".tar.xz", ".tar.zst", ".tgz")


def main() -> int:
    if len(sys.argv) != 2:
        print("usage: pick_asset.py <owner/repo>", file=sys.stderr)
        return 2

    url = "https://api.github.com/repos/%s/releases/latest" % sys.argv[1]
    try:
        req = urllib.request.Request(url, headers={"User-Agent": "paradise-ci"})
        with urllib.request.urlopen(req, timeout=30) as resp:
            data = json.load(resp)
    except Exception:
        print("")
        return 0

    for asset in data.get("assets", []):
        if asset.get("name", "").endswith(EXTS):
            print(asset["browser_download_url"])
            return 0

    print("")
    return 0


if __name__ == "__main__":
    sys.exit(main())

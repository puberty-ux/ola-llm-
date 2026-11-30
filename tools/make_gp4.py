#!/usr/bin/env python3
"""Write a PS4 pkg.gp4 project file for PkgTool.Core.

Replaces OpenOrbis' create-gp4, which builds a broken folder tree when files live in more than
one subfolder (PkgTool then fails with "Sequence contains no elements" in FindDir).

usage: make_gp4.py OUT CONTENT_ID FILE [FILE ...]
"""
import sys
from datetime import datetime, timezone
from xml.sax.saxutils import quoteattr


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    out, content_id, files = sys.argv[1], sys.argv[2], sys.argv[3:]

    # every folder that any file lives in, as a nested tree
    tree = {}
    for f in files:
        node = tree
        for part in f.split("/")[:-1]:
            node = node.setdefault(part, {})

    def dirs(node, indent):
        lines = []
        for name in sorted(node):
            pad = "\t" * indent
            if node[name]:
                lines.append(f"{pad}<dir targ_name={quoteattr(name)}>")
                lines += dirs(node[name], indent + 1)
                lines.append(f"{pad}</dir>")
            else:
                lines.append(f"{pad}<dir targ_name={quoteattr(name)} />")
        return lines

    ts = datetime.now(timezone.utc).strftime("%Y-%m-%d %H:%M:%S")
    file_lines = [f"\t\t<file targ_path={quoteattr(f)} orig_path={quoteattr(f)} />" for f in files]
    xml = "\n".join([
        '<?xml version="1.0"?>',
        '<psproject xmlns:xsd="http://www.w3.org/2001/XMLSchema" xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance" fmt="gp4" version="1000">',
        "\t<volume>",
        "\t\t<volume_type>pkg_ps4_app</volume_type>",
        "\t\t<volume_id>PS4VOLUME</volume_id>",
        f"\t\t<volume_ts>{ts}</volume_ts>",
        f'\t\t<package content_id="{content_id}" passcode="00000000000000000000000000000000" storage_type="digital50" app_type="full" />',
        '\t\t<chunk_info chunk_count="1" scenario_count="1">',
        "\t\t\t<chunks>",
        '\t\t\t\t<chunk id="0" layer_no="0" label="Chunk #0" />',
        "\t\t\t</chunks>",
        '\t\t\t<scenarios default_id="0">',
        '\t\t\t\t<scenario id="0" type="sp" initial_chunk_count="1" label="Scenario #0">0</scenario>',
        "\t\t\t</scenarios>",
        "\t\t</chunk_info>",
        "\t</volume>",
        '\t<files img_no="0">',
        *file_lines,
        "\t</files>",
        "\t<rootdir>",
        *dirs(tree, 2),
        "\t</rootdir>",
        "</psproject>",
        "",
    ])
    with open(out, "w") as fh:
        fh.write(xml)


if __name__ == "__main__":
    main()

#!/usr/bin/env python3
"""Copies the JavaScript in this folder into the Code nodes of the workflow files.

The two big Code nodes of the voice workflow are kept here as normal .js files
so they can be read, diffed and tested (server/tests/test_understand.js).
After editing one, run:

    python3 server/workflows/src/build.py

then import the workflow again (server/setup-n8n.sh). If you edit the node in
the n8n editor instead, copy your change back into the .js file.
"""
import json
import pathlib

SRC = pathlib.Path(__file__).parent
NODES = {   # workflow file -> {node name: source file}
    "1-deskbuddy-voice.json": {"Understand": "understand.js", "Parse reply": "parse_reply.js"},
}

for wf_name, mapping in NODES.items():
    path = SRC.parent / wf_name
    wf = json.loads(path.read_text())
    for node in wf["nodes"]:
        if node["name"] in mapping:
            node["parameters"]["jsCode"] = (SRC / mapping[node["name"]]).read_text()
            print(f"{wf_name}: {node['name']} <- {mapping[node['name']]}")
    path.write_text(json.dumps(wf, indent=2, ensure_ascii=False) + "\n")

#!/usr/bin/env python3
"""tel.py - one-shot DPDK telemetry query (the ch13 protocol), JSON out.

  python3 -I tel.py FILE_PREFIX CMD [CMD ...]

Prints one JSON object per command on its own line, e.g.
  {"/capstone/stats": {"rx_wire": 1003, ...}}
"""
import json, socket, sys
s = socket.socket(socket.AF_UNIX, socket.SOCK_SEQPACKET)
s.connect(f"/var/run/dpdk/{sys.argv[1]}/dpdk_telemetry.v2")
hello = json.loads(s.recv(1024))
for cmd in sys.argv[2:]:
    s.send(cmd.encode())
    print(json.dumps(json.loads(s.recv(hello["max_output_len"]))))

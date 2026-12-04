#!/usr/bin/env python3
"""swx_cli.py PORT CMD... - send commands to a running dpdk-pipeline over its
TCP CLI (what 'telnet 0.0.0.0 PORT' would do; telnet is not installed here)
and print the replies."""
import socket
import sys
import time

port = int(sys.argv[1])
for _ in range(50):                      # wait for the CLI to come up
    try:
        s = socket.create_connection(('127.0.0.1', port), timeout=2)
        break
    except OSError:
        time.sleep(0.2)
else:
    sys.exit('no CLI on port %d' % port)


def read_until_prompt():
    buf = b''
    s.settimeout(2)
    try:
        while not buf.rstrip().endswith(b'pipeline>'):
            chunk = s.recv(4096)
            if not chunk:
                break
            buf += chunk
    except socket.timeout:
        pass
    return buf.decode(errors='replace')


read_until_prompt()                      # banner + first prompt
for cmd in sys.argv[2:]:
    s.sendall(cmd.encode() + b'\n')
    out = read_until_prompt().replace('pipeline>', '').rstrip()
    print('pipeline> ' + cmd)
    print(out)
s.close()

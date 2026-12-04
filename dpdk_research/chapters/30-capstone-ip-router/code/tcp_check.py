#!/usr/bin/env python3
"""tcp_check.py - prove TCP to the router's address is served by the kernel.

  python3 -I tcp_check.py serve PORT SECONDS     (in the router's netns)
  python3 -I tcp_check.py connect IP PORT        (in a client netns)
"""
import socket, sys, time
if sys.argv[1] == "serve":
    srv = socket.socket(); srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("0.0.0.0", int(sys.argv[2]))); srv.listen(4); srv.settimeout(float(sys.argv[3]))
    try:
        while True:
            c, peer = srv.accept()
            c.sendall(b"hello from the Linux kernel next to the router\n"); c.close()
    except socket.timeout:
        pass
else:
    t0 = time.perf_counter()
    c = socket.create_connection((sys.argv[2], int(sys.argv[3])), timeout=3)
    data = c.recv(200).decode().strip()
    print(f"tcp_check: connected to {sys.argv[2]}:{sys.argv[3]} in "
          f"{(time.perf_counter()-t0)*1e3:.1f} ms, got: '{data}'")

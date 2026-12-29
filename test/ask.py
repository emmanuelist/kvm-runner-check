"""Asks a machine's monitor one thing: python3 ask.py PID WORDS..."""
import socket
import sys

with socket.socket(socket.AF_UNIX) as s:
    s.settimeout(5)
    s.connect("\0vx-hold-" + sys.argv[1])
    s.sendall((" ".join(sys.argv[2:]) + "\n").encode())
    print(s.recv(4096).decode().strip())

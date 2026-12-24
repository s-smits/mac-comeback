# Is the password on standard input that of the account named, on this Mac? For comeback.sh.
# Exit 0 for yes and 3 for no; anything else is no answer.
# dscl empties its input just before it asks, so the password must wait for the question: sent at once it is
# lost, and dscl waits for ever. It never stands in an argument.
import os
import pty
import signal
import sys

signal.alarm(30)
word = sys.stdin.buffer.readline().rstrip(b"\n")
child, tty = pty.fork()
if child == 0:
    os.execv("/usr/bin/dscl", ["dscl", ".", "-authonly", sys.argv[1]])
seen = b""
while b"assword:" not in seen:
    seen += os.read(tty, 1024)
os.write(tty, word + b"\n")
try:
    while os.read(tty, 1024):
        pass
except OSError:
    pass
sys.exit(3 if os.waitpid(child, 0)[1] else 0)

import os, re, sys, termios, time, select
# at.py <port> <wait_s> <cmd>... : send AT commands, print replies with digit runs >= 9 masked
port, wait = sys.argv[1], float(sys.argv[2])
fd = os.open(port, os.O_RDWR | os.O_NOCTTY)
try:
    a = termios.tcgetattr(fd); a[3] &= ~(termios.ECHO | termios.ICANON); termios.tcsetattr(fd, termios.TCSANOW, a)
except termios.error: pass
def rd(t):
    out, end = b"", time.time() + t
    while time.time() < end:
        r, _, _ = select.select([fd], [], [], 0.2)
        if r: out += os.read(fd, 4096)
    return out.decode(errors="replace")
for c in sys.argv[3:]:
    if c.startswith("sleep="): time.sleep(float(c[6:])); continue
    os.write(fd, (c + "\r").encode())
    txt = re.sub(r"\d{9,}", "#########", rd(wait))
    print(">>", c); print("  " + "\n  ".join(l for l in txt.splitlines() if l.strip()))

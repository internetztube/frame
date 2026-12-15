#!/usr/bin/env python3
# Logs the board's serial output to serial.log (reconnects after resets/flashing)
# and forwards lines written to the fifo serial.in as commands:
#   echo "app news" > firmware/serial.in
import glob, os, select, serial, time

here = os.path.dirname(os.path.abspath(__file__))
fifo = os.path.join(here, 'serial.in')
if not os.path.exists(fifo):
    os.mkfifo(fifo)
cmd_fd = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
log = open(os.path.join(here, 'serial.log'), 'a', buffering=1)

while True:
    try:
        port = (glob.glob('/dev/cu.usbmodem*') or [None])[0]
        if not port:
            time.sleep(0.5)
            continue
        s = serial.Serial(port, 115200, timeout=0.2)
        log.write(f'{time.strftime("%H:%M:%S")} --- connected {port}\n')
        while True:
            if select.select([cmd_fd], [], [], 0)[0]:
                data = os.read(cmd_fd, 1024)
                if data:
                    s.write(data)
                else:  # writer closed, reopen so the next echo works
                    os.close(cmd_fd)
                    cmd_fd = os.open(fifo, os.O_RDONLY | os.O_NONBLOCK)
            line = s.readline()
            if line:
                log.write(f'{time.strftime("%H:%M:%S")} {line.decode(errors="replace").rstrip()}\n')
    except (serial.SerialException, OSError):
        time.sleep(0.5)

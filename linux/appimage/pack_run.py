#!/usr/bin/env python3
"""Runs the packer behind a zenity progress window, for AppRun's Prepare (the game window, launcher.py, has its own).

  pack_run.py <log> <text> <command> [argument...]

The command's output goes to the log, its progress to the window. Cancel, closing the window or a signal to this process ends the command and everything it started, which has ended when
this returns. Exit status: 0 the command ended well and the window closed by itself, 75 cancelled (or the window did not close well), 1 it failed"""
import ctypes
import glob
import os
import re
import signal
import subprocess
import sys
import time

CANCELLED = 75
WINDOW_S = 10   # what the window gets, once the command ended, to read the rest of the output and close by itself
TERM_S = 3   # what the command gets to end by itself (a code rewrite whose workers got the signal too can wait for them for good)


def progress(line):
    """A line of the packer's output as zenity's, or ''. "progress N M" are the shaders (most of the time), the rest are steps"""
    m = re.match(r'progress (\d+) (\d+)', line)
    if m: return f'{5 + 90 * int(m[1]) // int(m[2])}\n# Shaders: {m[1]} of {m[2]}\n' if int(m[2]) else ''
    if 'rewriting' in line and not line.startswith('stage: '): return '2\n# Rewriting the game code...\n'
    return f'# {line[7:]}\n' if line.startswith('stage: ') else ''


def started():
    """The processes this one started, directly or not, that still run"""
    kids, out, todo = {}, [], [os.getpid()]
    for p in glob.glob('/proc/[0-9]*/stat'):
        try:
            with open(p, encoding='utf-8', errors='replace') as f: t = f.read()
        except OSError: continue
        a = t.rsplit(')', 1)[1].split(); kids.setdefault(int(a[1]), []).append((int(t.split(' ', 1)[0]), a[0]))
    while todo:
        for n, state in kids.get(todo.pop(), []):
            todo.append(n)
            if state not in 'ZX': out.append(n)
    return out


def end_all():
    """Ends them all, in whatever group or session: asked first, killed after TERM_S. Who loses its parent becomes a child of this process (run: the subreaper), so they are all gone
    when the kernel says it has no child left"""
    asked, end = set(), time.monotonic() + TERM_S
    while True:
        try:
            while os.waitpid(-1, os.WNOHANG)[0]: pass
        except ChildProcessError: return
        late = time.monotonic() >= end
        for n in started():
            if late or n not in asked:
                asked.add(n)
                try: os.kill(n, signal.SIGKILL if late else signal.SIGTERM)
                except OSError: pass
        time.sleep(0.05)


def run(log, text, command):
    stop = []   # (a signal only leaves a note: one that comes during the cleanup cannot cut it short)
    for s in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP): signal.signal(s, lambda n, _: stop.append(n))
    ctypes.CDLL(None).prctl(36, 1, 0, 0, 0)   # PR_SET_CHILD_SUBREAPER
    try: return packing(log, text, command, stop)
    finally: end_all()


def feed(window, left):
    """Gives the window what its pipe takes now, never waiting for it (one that stopped reading would hold everything here); returns what is left"""
    try:
        while left: left = left[os.write(window.stdin.fileno(), left):]
    except BlockingIOError: return left
    except OSError: pass   # (it is gone, or reads no more: its exit status tells)
    return b''


def packing(log, text, command, stop):
    with open(log, 'w') as out, open(log, encoding='utf-8', errors='replace', newline='\n') as seen:
        window = subprocess.Popen(['zenity', '--title=Prepare a game', '--width=520', '--progress', '--auto-close', '--ok-label=Close', '--text=' + text], stdin=subprocess.PIPE, bufsize=0,
                                  stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL); os.set_blocking(window.stdin.fileno(), False); left = b''
        # (close_fds: the command holds the stage's lock too, which AppRun has open)
        job = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=out, stderr=subprocess.STDOUT, start_new_session=True, close_fds=False); rest = ''
        while True:
            rc = job.poll(); *lines, rest = (rest + seen.read()).split('\n')
            left = feed(window, left + ''.join(map(progress, lines)).encode())
            if stop: return CANCELLED
            if rc is not None: break
            if window.poll() is not None: return CANCELLED
            time.sleep(0.1)
        end = time.monotonic() + WINDOW_S
        while window.poll() is None and not stop and time.monotonic() < end:
            left = feed(window, left)
            if not left: window.stdin.close()   # (the end of the output closes the window)
            time.sleep(0.05)
        if stop or window.poll() != 0: return CANCELLED   # (Cancel at the last moment counts, and so does a window that never said the end was seen: still open, or failed)
        return 0 if rc == 0 else 1


if __name__ == '__main__':
    if len(sys.argv) < 4: sys.exit(__doc__)
    sys.exit(run(sys.argv[1], sys.argv[2], sys.argv[3:]))

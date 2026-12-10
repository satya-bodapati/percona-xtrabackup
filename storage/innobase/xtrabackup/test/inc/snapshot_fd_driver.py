#!/usr/bin/env python3
"""Peer of xtrabackup --snapshot-control-fd for the test suite.

Plays the part of the operator sidecar: it creates a socketpair, starts
xtrabackup with one end as --snapshot-control-fd, and answers the hand-off
according to a scenario.

    snapshot_fd_driver.py SCENARIO [--snapshot-cmd CMD] -- xtrabackup ARGS...

Scenarios:
    done         send two meta lines and "done <id>"
    abort        send "abort"
    eof          close the socket without answering
    timeout      never answer
    garbage      send a line that is no command
    long         send a line longer than 4096 bytes
    bad_id       send "done" with an invalid snapshot ID
    bad_meta     send a meta line with an invalid key
    wrong_state  send "datadir <path>", which is not expected while ready

--snapshot-cmd is a shell command run after "ready" arrives and before the
answer is sent; the tests take their simulated snapshot with it.

Every line received from xtrabackup is printed as "RECV: <line>" on standard
error, because standard output carries the stream of xtrabackup. The exit
status is that of xtrabackup, or 99 if xtrabackup did not follow the
protocol.
"""

import json
import os
import socket
import subprocess
import sys


def main():
    args = sys.argv[1:]
    if "--" not in args or not args:
        sys.exit(__doc__)
    split = args.index("--")
    own, command = args[:split], args[split + 1:]
    scenario = own[0]
    snapshot_cmd = None
    if "--snapshot-cmd" in own:
        snapshot_cmd = own[own.index("--snapshot-cmd") + 1]

    ours, theirs = socket.socketpair(socket.AF_UNIX, socket.SOCK_STREAM)
    proc = subprocess.Popen(
        command + ["--snapshot-control-fd=%d" % theirs.fileno()],
        pass_fds=[theirs.fileno()])
    theirs.close()

    reader = ours.makefile("r", encoding="ascii", newline="\n")
    protocol_ok = True

    def recv():
        line = reader.readline()
        if line:
            print("RECV: " + line.rstrip("\n"), file=sys.stderr, flush=True)
        return line

    def send(text):
        try:
            ours.sendall(text.encode("ascii"))
        except OSError as e:
            print("SEND FAILED: %s" % e, file=sys.stderr, flush=True)

    line = recv()
    if not line:
        print("NO READY LINE", file=sys.stderr, flush=True)
        sys.exit(proc.wait() or 99)

    ready = json.loads(line)
    for key in ("v", "state", "backup_id", "mode", "from_lsn", "timeout"):
        if key not in ready:
            print("READY LINE LACKS %s" % key, file=sys.stderr, flush=True)
            protocol_ok = False
    if ready.get("state") != "ready" or ready.get("v") != 1:
        print("BAD READY LINE", file=sys.stderr, flush=True)
        protocol_ok = False

    if snapshot_cmd:
        subprocess.check_call(snapshot_cmd, shell=True)

    snapshot_id = "fd-snap-" + str(ready.get("backup_id"))

    if scenario == "done":
        send("meta provider=test\n")
        send("meta region=eu-west-1\n")
        send("done %s\n" % snapshot_id)
        finishing = recv()
        if not finishing or json.loads(finishing).get("state") != "finishing":
            print("NO FINISHING LINE", file=sys.stderr, flush=True)
            protocol_ok = False
        elif json.loads(finishing).get("snapshot_id") != snapshot_id:
            print("FINISHING LINE HAS THE WRONG SNAPSHOT ID", file=sys.stderr, flush=True)
            protocol_ok = False
    elif scenario == "abort":
        send("abort\n")
    elif scenario == "eof":
        reader.close()
        ours.close()
    elif scenario == "timeout":
        pass
    elif scenario == "garbage":
        send("hello world\n")
    elif scenario == "long":
        send("done " + "a" * 5000 + "\n")
    elif scenario == "bad_id":
        send("done snap 1;\n")
    elif scenario == "bad_meta":
        send("meta Provider=test\n")
    elif scenario == "wrong_state":
        send("datadir /tmp\n")
    else:
        sys.exit("unknown scenario " + scenario)

    if scenario != "eof":
        # The final outcome, then EOF when xtrabackup exits
        while recv():
            pass

    rc = proc.wait()
    print("EXIT: %d" % rc, file=sys.stderr, flush=True)
    if not protocol_ok:
        sys.exit(99)
    sys.exit(rc if rc >= 0 else 1)


if __name__ == "__main__":
    main()

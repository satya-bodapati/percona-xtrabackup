// pxb-snapshot-demo takes a snapshot backup the way the sidecar of an
// operator does: it starts xtrabackup with a control channel on fd 3,
// waits until xtrabackup is ready, has a program take the snapshot, and
// answers with the snapshot ID.
//
//	pxb-snapshot-demo -snapshot-exec /path/take-snapshot -out stash.xbstream \
//	    -- xtrabackup --backup --stream=xbstream --target-dir=/tmp/pxb
//
// The program given with -snapshot-exec gets PXB_BACKUP_ID in its
// environment and prints the snapshot ID as the last line of its output.
// The demo adds --snapshot and --snapshot-control-fd=3 to the xtrabackup
// command. The stream of xtrabackup, the stash, goes to the file given
// with -out; an operator pipes it to xbcloud instead.
//
// The final status is printed as JSON. The exit status is 0 only if the
// backup is complete.
package main

import (
	"context"
	"encoding/json"
	"errors"
	"flag"
	"fmt"
	"os"
	"os/exec"
	"strings"
	"time"

	"pxbsnapshot/snapshotctl"
)

func main() {
	snapshotExec := flag.String("snapshot-exec", "",
		"program that takes the snapshot and prints its ID")
	out := flag.String("out", "", "file for the stream of xtrabackup")
	flag.Parse()
	if *snapshotExec == "" || *out == "" || flag.NArg() < 1 {
		fmt.Fprintln(os.Stderr,
			"usage: pxb-snapshot-demo -snapshot-exec PROGRAM -out FILE -- xtrabackup ARGS")
		os.Exit(2)
	}

	st, err := run(*snapshotExec, *out, flag.Args())
	json.NewEncoder(os.Stdout).Encode(st) //nolint:errcheck
	if err != nil {
		fmt.Fprintln(os.Stderr, "pxb-snapshot-demo:", err)
	}
	if !st.Complete {
		os.Exit(1)
	}
}

func run(snapshotExec, out string, xbCmd []string) (snapshotctl.Status, error) {
	stream, err := os.Create(out)
	if err != nil {
		return snapshotctl.Status{}, err
	}
	defer stream.Close() //nolint:errcheck

	ctl, child, err := snapshotctl.New()
	if err != nil {
		return snapshotctl.Status{}, err
	}

	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()

	args := append(append([]string{}, xbCmd[1:]...),
		"--snapshot", "--snapshot-control-fd=3")
	xtrabackup := exec.CommandContext(ctx, xbCmd[0], args...)
	xtrabackup.Stdout = stream
	xtrabackup.Stderr = os.Stderr
	xtrabackup.ExtraFiles = []*os.File{child} // fd 3 in xtrabackup

	if err := xtrabackup.Start(); err != nil {
		child.Close() //nolint:errcheck
		return ctl.Finish(err), err
	}
	child.Close() //nolint:errcheck // xtrabackup has its own copy

	// The reader of the channel. If xtrabackup reports a failure, there is
	// nothing left to answer.
	runErr := make(chan error, 1)
	go func() { runErr <- ctl.Run(ctx) }()

	// What the controller does: poll until xtrabackup is ready, take the
	// snapshot, answer.
	answerErr := answer(ctx, ctl, snapshotExec)
	if answerErr != nil {
		// Give up. If xtrabackup is not waiting for an answer, stop it:
		// cancelling kills the process and closes the channel.
		if ctl.Abort() != nil {
			cancel()
		}
	}

	// Run ends by itself when xtrabackup exits: the channel closes. Do
	// not cancel before that, or a done line that is still unread is lost.
	waitErr := xtrabackup.Wait()
	<-runErr

	err = errors.Join(answerErr, waitErr)
	return ctl.Finish(err), err
}

// answer waits for the ready state, runs the snapshot program and sends
// its snapshot ID to xtrabackup.
func answer(ctx context.Context, ctl *snapshotctl.Control, snapshotExec string) error {
	var st snapshotctl.Status
	for {
		st = ctl.Status()
		if st.State == snapshotctl.StateReady {
			break
		}
		if st.State != "" {
			return fmt.Errorf("xtrabackup is %s before it was ready: %s",
				st.State, st.Message)
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(100 * time.Millisecond):
		}
	}

	// DDL is blocked on the server from here until xtrabackup has the
	// answer.
	take := exec.CommandContext(ctx, snapshotExec)
	take.Env = append(os.Environ(), "PXB_BACKUP_ID="+st.BackupID)
	take.Stderr = os.Stderr
	output, err := take.Output()
	if err != nil {
		return fmt.Errorf("snapshot program: %w", err)
	}
	lines := strings.Split(strings.TrimSpace(string(output)), "\n")
	snapshotID := strings.TrimSpace(lines[len(lines)-1])

	return ctl.Done(snapshotID, map[string]string{"taken_by": "pxb-snapshot-demo"})
}

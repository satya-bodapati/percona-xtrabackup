package snapshotctl

import (
	"bufio"
	"context"
	"errors"
	"fmt"
	"net"
	"strings"
	"testing"
	"time"
)

const readyLine = `{"v":1,"state":"ready","backup_id":"b-1","mode":"keep","from_lsn":100,"timeout":300}`

// peer plays xtrabackup on the other end of the channel.
type peer struct {
	conn net.Conn
	r    *bufio.Reader
}

func start(t *testing.T) (*Control, *peer, chan error, context.CancelFunc) {
	t.Helper()
	ctl, child, err := New()
	if err != nil {
		t.Fatal(err)
	}
	conn, err := net.FileConn(child)
	child.Close() //nolint:errcheck
	if err != nil {
		t.Fatal(err)
	}
	t.Cleanup(func() { conn.Close() }) //nolint:errcheck

	ctx, cancel := context.WithCancel(context.Background())
	t.Cleanup(cancel)
	done := make(chan error, 1)
	go func() { done <- ctl.Run(ctx) }()
	return ctl, &peer{conn: conn, r: bufio.NewReader(conn)}, done, cancel
}

func (p *peer) send(t *testing.T, line string) {
	t.Helper()
	if _, err := fmt.Fprintln(p.conn, line); err != nil {
		t.Fatal(err)
	}
}

func (p *peer) read(t *testing.T) string {
	t.Helper()
	p.conn.SetReadDeadline(time.Now().Add(5 * time.Second)) //nolint:errcheck
	line, err := p.r.ReadString('\n')
	if err != nil {
		t.Fatalf("read from parent: %v", err)
	}
	return strings.TrimSuffix(line, "\n")
}

func waitState(t *testing.T, ctl *Control, state string) Status {
	t.Helper()
	for i := 0; i < 500; i++ {
		if st := ctl.Status(); st.State == state {
			return st
		}
		time.Sleep(10 * time.Millisecond)
	}
	t.Fatalf("state %q not reached, status %+v", state, ctl.Status())
	return Status{}
}

func waitRun(t *testing.T, done chan error) error {
	t.Helper()
	select {
	case err := <-done:
		return err
	case <-time.After(5 * time.Second):
		t.Fatal("Run did not return")
		return nil
	}
}

func TestDone(t *testing.T) {
	ctl, p, done, _ := start(t)

	if err := ctl.Done("snap-1", nil); err == nil {
		t.Fatal("Done before ready was accepted")
	}

	p.send(t, readyLine)
	st := waitState(t, ctl, StateReady)
	if st.BackupID != "b-1" || st.FromLSN != 100 || st.Timeout != 300 {
		t.Fatalf("ready status %+v", st)
	}

	meta := map[string]string{"provider": "csi", "class": "fast ssd"}
	if err := ctl.Done("ns/snap-1", meta); err != nil {
		t.Fatal(err)
	}
	for _, want := range []string{"meta class=fast ssd", "meta provider=csi",
		"done ns/snap-1"} {
		if got := p.read(t); got != want {
			t.Fatalf("xtrabackup got %q, want %q", got, want)
		}
	}
	if err := ctl.Abort(); err == nil {
		t.Fatal("a second answer was accepted")
	}

	p.send(t, `{"v":1,"state":"finishing","snapshot_id":"ns/snap-1"}`)
	p.send(t, `{"v":1,"state":"done","backup_id":"b-1","snapshot_id":"ns/snap-1",`+
		`"lsn_end":200,"binlog_file":"binlog.000003","binlog_pos":157,`+
		`"gtid_executed":"uuid:1-5"}`)
	if err := waitRun(t, done); err != nil {
		t.Fatal(err)
	}

	st = ctl.Status()
	if st.State != StateDone || st.Complete {
		t.Fatalf("status before Finish %+v", st)
	}
	// Fields of earlier lines are kept
	if st.FromLSN != 100 || st.LSNEnd != 200 || st.BinlogPos != 157 ||
		st.GTIDExecuted != "uuid:1-5" {
		t.Fatalf("done status %+v", st)
	}
	if st = ctl.Finish(nil); !st.Complete || st.State != StateDone {
		t.Fatalf("status after Finish %+v", st)
	}
}

func TestInvalidAnswers(t *testing.T) {
	ctl, p, _, _ := start(t)
	p.send(t, readyLine)
	waitState(t, ctl, StateReady)

	if err := ctl.Done("bad id", nil); err == nil {
		t.Fatal("a snapshot id with a space was accepted")
	}
	if err := ctl.Done(strings.Repeat("a", 256), nil); err == nil {
		t.Fatal("a snapshot id of 256 characters was accepted")
	}
	if err := ctl.Done("ok", map[string]string{"Bad-Key": "v"}); err == nil {
		t.Fatal("an invalid metadata key was accepted")
	}
	if err := ctl.Done("ok", map[string]string{"k": "line\nbreak"}); err == nil {
		t.Fatal("a metadata value with a newline was accepted")
	}
	// None of them used up the one answer
	if err := ctl.Abort(); err != nil {
		t.Fatal(err)
	}
	if got := p.read(t); got != "abort" {
		t.Fatalf("xtrabackup got %q", got)
	}
}

// A failure while xtrabackup waits for the answer must show in the status.
func TestFailedWhileWaiting(t *testing.T) {
	ctl, p, done, _ := start(t)
	p.send(t, readyLine)
	waitState(t, ctl, StateReady)

	p.send(t, `{"v":1,"state":"failed","reason":"timeout","message":"no answer"}`)
	if err := waitRun(t, done); err == nil {
		t.Fatal("Run returned nil after failed")
	}
	st := ctl.Status()
	if st.State != StateFailed || st.Reason != "timeout" {
		t.Fatalf("status %+v", st)
	}
	if err := ctl.Done("snap-1", nil); err == nil {
		t.Fatal("Done after failed was accepted")
	}
	// Finish keeps the reason of xtrabackup
	if st = ctl.Finish(errors.New("exit status 1")); st.Reason != "timeout" ||
		st.Complete {
		t.Fatalf("status after Finish %+v", st)
	}
}

func TestPeerLost(t *testing.T) {
	ctl, p, done, _ := start(t)
	p.send(t, readyLine)
	waitState(t, ctl, StateReady)

	p.conn.Close() //nolint:errcheck
	if err := waitRun(t, done); err == nil {
		t.Fatal("Run returned nil after the channel closed")
	}
	if st := ctl.Status(); st.State != StateFailed || st.Reason != ReasonPeerLost {
		t.Fatalf("status %+v", st)
	}
}

// Cancelling the context closes the channel: xtrabackup sees its peer go.
func TestCancel(t *testing.T) {
	ctl, p, done, cancel := start(t)
	p.send(t, readyLine)
	waitState(t, ctl, StateReady)

	cancel()
	if err := waitRun(t, done); !errors.Is(err, context.Canceled) {
		t.Fatalf("Run returned %v", err)
	}
	p.conn.SetReadDeadline(time.Now().Add(5 * time.Second)) //nolint:errcheck
	if _, err := p.r.ReadString('\n'); err == nil {
		t.Fatal("xtrabackup did not see the channel close")
	}
	if st := ctl.Status(); st.State != StateFailed || st.Reason != ReasonSidecar {
		t.Fatalf("status %+v", st)
	}
}

// done from xtrabackup is not a complete backup if the upload failed.
func TestUploadFailedAfterDone(t *testing.T) {
	ctl, p, done, _ := start(t)
	p.send(t, readyLine)
	waitState(t, ctl, StateReady)
	if err := ctl.Done("snap-1", nil); err != nil {
		t.Fatal(err)
	}
	p.send(t, `{"v":1,"state":"done","snapshot_id":"snap-1","lsn_end":200}`)
	if err := waitRun(t, done); err != nil {
		t.Fatal(err)
	}

	st := ctl.Finish(errors.New("xbcloud: exit status 1"))
	if st.Complete || st.State != StateFailed || st.Reason != ReasonSidecar {
		t.Fatalf("status %+v", st)
	}
}

func TestExitWithoutDone(t *testing.T) {
	ctl, _, _, _ := start(t)
	if st := ctl.Finish(nil); st.Complete || st.State != StateFailed {
		t.Fatalf("status %+v", st)
	}
}

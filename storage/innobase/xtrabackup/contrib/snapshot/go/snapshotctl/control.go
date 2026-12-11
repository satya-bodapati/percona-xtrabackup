// Package snapshotctl is the parent's end of the channel that xtrabackup
// opens with --snapshot-control-fd.
//
// xtrabackup writes one JSON line per state: ready, finishing, then done or
// failed. In the ready state it waits for "done <snapshot-id>", optionally
// preceded by "meta <key>=<value>" lines, or for "abort".
//
// The package uses only the standard library, so that it can be copied
// into the sidecar of an operator.
package snapshotctl

import (
	"bufio"
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"net"
	"os"
	"regexp"
	"sort"
	"strings"
	"sync"
	"syscall"
)

// States of a snapshot backup, as xtrabackup reports them.
const (
	StateReady     = "ready"
	StateFinishing = "finishing"
	StateDone      = "done"
	StateFailed    = "failed"
)

// Reasons for a failure that are set by this package, not by xtrabackup.
const (
	// ReasonPeerLost: the channel closed before xtrabackup reported done.
	ReasonPeerLost = "peer_lost"
	// ReasonSidecar: the caller reported an error with Finish, for example
	// a failed upload of the stash.
	ReasonSidecar = "sidecar"
)

// Status is what is known about a snapshot backup. The fields are filled
// from the lines xtrabackup sends; a field keeps its value when a later
// line does not have it.
type Status struct {
	// State is empty until xtrabackup is ready.
	State    string `json:"state"`
	BackupID string `json:"backup_id,omitempty"`
	FromLSN  uint64 `json:"from_lsn,omitempty"`
	// Timeout is how many seconds xtrabackup waits in the ready state.
	Timeout      uint64 `json:"timeout,omitempty"`
	SnapshotID   string `json:"snapshot_id,omitempty"`
	LSNEnd       uint64 `json:"lsn_end,omitempty"`
	BinlogFile   string `json:"binlog_file,omitempty"`
	BinlogPos    uint64 `json:"binlog_pos,omitempty"`
	GTIDExecuted string `json:"gtid_executed,omitempty"`
	Reason       string `json:"reason,omitempty"`
	Message      string `json:"message,omitempty"`
	// Complete is set by Finish: xtrabackup reported done AND everything
	// that stores the stash ended without an error. A backup can be used
	// only if Complete is true.
	Complete bool `json:"complete"`
}

var (
	snapshotIDRe = regexp.MustCompile(`^[A-Za-z0-9._:/-]{1,255}$`)
	metaKeyRe    = regexp.MustCompile(`^[a-z0-9_]{1,64}$`)
	metaValueRe  = regexp.MustCompile(`^[\x20-\x7e]{0,255}$`)
)

// MaxMetadata is the number of metadata pairs xtrabackup accepts.
const MaxMetadata = 32

// Control is the parent's end of the channel.
type Control struct {
	conn net.Conn

	mu      sync.Mutex
	status  Status
	replied bool
}

// New creates the channel. The returned file is the end for xtrabackup:
// put it in exec.Cmd.ExtraFiles[0], which makes it fd 3 in the child, pass
// --snapshot-control-fd=3, and close the file in the parent right after
// Cmd.Start.
func New() (*Control, *os.File, error) {
	fds, err := syscall.Socketpair(syscall.AF_UNIX,
		syscall.SOCK_STREAM|syscall.SOCK_CLOEXEC, 0)
	if err != nil {
		return nil, nil, fmt.Errorf("socketpair: %w", err)
	}
	parent := os.NewFile(uintptr(fds[0]), "pxb-snapshot-control")
	child := os.NewFile(uintptr(fds[1]), "pxb-snapshot-control-child")

	conn, err := net.FileConn(parent)
	parent.Close() //nolint:errcheck // FileConn duplicated it
	if err != nil {
		child.Close() //nolint:errcheck
		return nil, nil, fmt.Errorf("file conn: %w", err)
	}
	return &Control{conn: conn}, child, nil
}

// Status returns the current status.
func (c *Control) Status() Status {
	c.mu.Lock()
	defer c.mu.Unlock()
	return c.status
}

// Done tells xtrabackup that the snapshot is taken: its point in time is
// fixed. metadata is stored with the backup and can be nil. Done fails if
// xtrabackup is not in the ready state or already has an answer.
func (c *Control) Done(snapshotID string, metadata map[string]string) error {
	if !snapshotIDRe.MatchString(snapshotID) {
		return fmt.Errorf("invalid snapshot id %q", snapshotID)
	}
	if len(metadata) > MaxMetadata {
		return fmt.Errorf("%d metadata pairs, at most %d are allowed",
			len(metadata), MaxMetadata)
	}

	keys := make([]string, 0, len(metadata))
	for k, v := range metadata {
		if !metaKeyRe.MatchString(k) {
			return fmt.Errorf("invalid metadata key %q", k)
		}
		if !metaValueRe.MatchString(v) {
			return fmt.Errorf("invalid metadata value for key %q", k)
		}
		keys = append(keys, k)
	}
	sort.Strings(keys)

	var b strings.Builder
	for _, k := range keys {
		fmt.Fprintf(&b, "meta %s=%s\n", k, metadata[k])
	}
	fmt.Fprintf(&b, "done %s\n", snapshotID)
	return c.reply(b.String())
}

// Abort tells xtrabackup to give up. It fails if xtrabackup is not in the
// ready state or already has an answer.
func (c *Control) Abort() error { return c.reply("abort\n") }

func (c *Control) reply(lines string) error {
	c.mu.Lock()
	defer c.mu.Unlock()

	if c.status.State != StateReady {
		return fmt.Errorf("xtrabackup is not waiting for a snapshot (state %q)",
			c.status.State)
	}
	if c.replied {
		return errors.New("xtrabackup already has an answer")
	}
	// Set before the write: after a failed write the channel is unusable.
	c.replied = true
	if _, err := c.conn.Write([]byte(lines)); err != nil {
		return fmt.Errorf("write to xtrabackup: %w", err)
	}
	return nil
}

func (c *Control) fail(reason, message string) {
	c.mu.Lock()
	defer c.mu.Unlock()
	if c.status.State != StateFailed {
		c.status.State = StateFailed
		c.status.Reason = reason
		c.status.Message = message
	}
}

// Run reads the lines of xtrabackup until it reports done or failed, or
// the channel closes. It returns nil only after done. Run it next to the
// xtrabackup process, with a context that is cancelled when that process
// or the upload fails: cancelling closes the channel, which xtrabackup in
// the ready state takes as the loss of its peer.
//
// Run keeps reading while xtrabackup waits for an answer, so a failure in
// that time, such as the timeout, shows in Status.
func (c *Control) Run(ctx context.Context) error {
	defer c.conn.Close() //nolint:errcheck

	stop := context.AfterFunc(ctx, func() { c.conn.Close() }) //nolint:errcheck
	defer stop()

	r := bufio.NewReader(c.conn)
	for {
		line, err := r.ReadBytes('\n')
		if err != nil {
			if ctx.Err() != nil {
				c.fail(ReasonSidecar, "cancelled: "+ctx.Err().Error())
				return ctx.Err()
			}
			c.fail(ReasonPeerLost,
				"the control channel closed before xtrabackup reported done")
			return fmt.Errorf("control channel: %w", err)
		}

		c.mu.Lock()
		st := c.status
		if err := json.Unmarshal(line, &st); err != nil {
			c.mu.Unlock()
			c.fail("protocol", fmt.Sprintf("bad line from xtrabackup: %q", line))
			return fmt.Errorf("bad line from xtrabackup %q: %w", line, err)
		}
		// Only Finish sets it.
		st.Complete = false
		c.status = st
		c.mu.Unlock()

		switch st.State {
		case StateDone:
			return nil
		case StateFailed:
			return fmt.Errorf("xtrabackup snapshot backup failed: %s: %s",
				st.Reason, st.Message)
		}
	}
}

// Finish records how the whole backup ended and returns the final status.
// Call it once, after xtrabackup and everything that stores its stream
// have exited, with their error or nil. Keep the returned status for as
// long as the backup can be asked about: the Control is of no use after
// this.
//
// xtrabackup reports done when it has written its stream. That alone does
// not mean that the stash is stored; Complete does.
func (c *Control) Finish(err error) Status {
	c.mu.Lock()
	defer c.mu.Unlock()

	switch {
	case err == nil && c.status.State == StateDone:
		c.status.Complete = true
	case c.status.State == StateFailed:
		// Keep the reason xtrabackup gave.
	case err != nil:
		c.status.State = StateFailed
		c.status.Reason = ReasonSidecar
		c.status.Message = err.Error()
	default:
		c.status.State = StateFailed
		c.status.Reason = ReasonPeerLost
		c.status.Message = "xtrabackup exited without reporting done"
	}
	return c.status
}

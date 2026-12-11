# Reference snapshot commands

Programs for `xtrabackup --backup --snapshot --snapshot-command=...`. Each
takes a storage snapshot of the volume with the MySQL data directory and
prints the snapshot ID as its last line. They are starting points: read the
header of the one you use, and adapt it to your storage.

| Program | Storage | What you set |
| --- | --- | --- |
| `pxb-snap-zfs` | ZFS dataset | nothing; `PXB_ZFS_DATASET` to override |
| `pxb-snap-lvm` | LVM thin volume | `PXB_LVM_VG`, `PXB_LVM_LV` |
| `pxb-snap-ebs` | Amazon EBS volume | `PXB_EBS_VOLUME_ID` |

They have been run against stub commands only, not yet against real ZFS,
LVM or EBS.

xtrabackup returns when its own files are written. It does not wait for
the storage to finish a snapshot that is uploaded in the background, as on
EBS; wait for that in the script that calls xtrabackup, for example with
`aws ec2 wait snapshot-completed`.

The contract between xtrabackup and such a program is described in the
documentation, under Backup Scenarios, Snapshot Backup.

# Reference code for a parent process

`go/` holds Go code for `xtrabackup --backup --snapshot
--snapshot-control-fd=3`, the way the sidecar of a Kubernetes operator uses
it. It needs only the Go standard library.

| Path | What it is |
| --- | --- |
| `go/snapshotctl` | The parent's end of the control channel, with unit tests. Meant to be copied |
| `go/cmd/pxb-snapshot-demo` | A program that takes a snapshot backup with it: starts xtrabackup, runs a program of yours for the snapshot, answers, prints the final status |

`operator/` holds what was prepared for percona-server-mysql-operator:

| Path | What it is |
| --- | --- |
| `operator/0001-sidecar-snapshot-backups.patch` | The sidecar part, against the operator at commit 88399f3: `snapshotctl`, the changes to the create-backup handler, three endpoints for the controller and their client. It builds and its unit tests pass. It has not run in a cluster |
| `operator/controller_sketch.go.txt` | The controller part: when to take the VolumeSnapshot, when to answer, when a backup is usable. Not compiled |

```
$ cd go
$ go test ./...
$ go build -o /tmp/pxb-snapshot-demo ./cmd/pxb-snapshot-demo
```

`pxb-snapshot-demo` is tested against xtrabackup by
`suites/snapshot/go_control.sh`, which runs when `PXB_SNAPSHOT_DEMO` names
the built program.

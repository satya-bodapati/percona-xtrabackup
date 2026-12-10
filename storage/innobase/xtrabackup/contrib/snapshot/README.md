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

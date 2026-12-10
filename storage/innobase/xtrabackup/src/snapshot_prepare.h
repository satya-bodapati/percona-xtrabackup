/******************************************************
Copyright (c) 2026 Percona LLC and/or its affiliates.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; version 2 of the License.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA 02111-1307 USA

*******************************************************/

#ifndef XTRABACKUP_SNAPSHOT_PREPARE_H
#define XTRABACKUP_SNAPSHOT_PREPARE_H

/** @file
--prepare of a snapshot backup: the data files come from a storage snapshot
of the data volume, not from a page-by-page copy, so they can hold torn
pages that must be repaired from the doublewrite files before redo is
applied. */

/** True when this --prepare repairs torn pages from the doublewrite files
of the backup. Set before innodb_init_param(). */
extern bool xb_snapshot_recover_torn_pages;

/** Directory of the doublewrite files, relative to the target directory.
Read from innodb_doublewrite_dir in backup-my.cnf; nullptr means the target
directory itself. */
extern char *xb_snapshot_doublewrite_dir;

/** Point InnoDB recovery at the doublewrite files of a snapshot backup and
make it load them. The doublewrite mode itself stays OFF, so --prepare never
writes to these files and they stay intact for a rerun.
@return false if the doublewrite directory is not usable */
[[nodiscard]] bool xb_snapshot_dblwr_recovery_init();

/** Remove the doublewrite files of a snapshot backup after a successful
--prepare. Every torn page has been repaired by then and the server creates
new files when it starts.
@return false if a file could not be removed */
[[nodiscard]] bool xb_snapshot_dblwr_remove_files();

#endif /* XTRABACKUP_SNAPSHOT_PREPARE_H */

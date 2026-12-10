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

#include <string>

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

/** Name of the directory, inside a datadir restored from a snapshot, where
the user places the stash before --prepare. */
#define SNAPSHOT_STASH_DIR ".pxb_stash"

/** The snapshot step of --prepare. Detects a datadir restored from a
snapshot with its stash in .pxb_stash/, checks that the two belong
together, and assembles them into one directory that the rest of --prepare
treats like a backup: the redo, binary logs and other files of the snapshot
that must not be used are deleted and the stash files are moved in. Every
step can be repeated, so an interrupted --prepare can be run again.

Sets xb_snapshot_recover_torn_pages when the target is a snapshot backup.
An ordinary backup is left untouched.
@param[in]  target_dir  absolute path of --target-dir
@return false, after printing an error, if --prepare must not continue */
[[nodiscard]] bool xb_snapshot_prepare(const char *target_dir);

/** Check that a directory read from backup-my.cnf stays inside the target
directory. A snapshot holds only the data volume, so a path that leaves it
cannot be right.
@param[in]  dir  directory as configured
@return true if the path is relative and has no ".." component */
[[nodiscard]] bool xb_snapshot_dir_is_inside(const std::string &dir);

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

/******************************************************
Copyright (c) 2026 Percona LLC and/or its affiliates.

Stub of the replication asynchronous connection failover configuration
handler.

This program is free software; you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation; version 2 of the License.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program; if not, write to the Free Software
Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA

*******************************************************/

/** @file rpl_acf_stub.cc
The server implementation of Rpl_acf_configuration_handler, in
sql/rpl_async_conn_failover_configuration_propagation.cc, is the only code
linked into xtrabackup that needs protobuf. It sends the failover
configuration to Group Replication members. The handler is created only by
mysqld (init_server_components()), never by xtrabackup, so none of these
functions is called.

This file replaces that implementation in the xtrabackup build, see
sql/CMakeLists.txt, so that protobuf and abseil do not have to be built,
linked or packaged. It defines only the functions that the replication code
linked into xtrabackup refers to. Each of them aborts, in release builds too:
reaching one means xtrabackup started to run server replication code. */

#include <cstdio>

#include "my_dbug.h"
#include "sql/rpl_async_conn_failover_configuration_propagation.h"

/** Report a call into the failover configuration handler and abort.
@param[in]  func  name of the function that was called */
[[noreturn]] static void not_in_xtrabackup(const char *func) {
  fprintf(stderr,
          "xtrabackup: %s() must not be called: xtrabackup is built without "
          "the replication failover configuration handler\n",
          func);
  my_abort();
}

Rpl_acf_status_configuration::Rpl_acf_status_configuration() {
  not_in_xtrabackup(__func__);
}

Rpl_acf_status_configuration::~Rpl_acf_status_configuration() {
  not_in_xtrabackup(__func__);
}

Rpl_acf_configuration_handler::Rpl_acf_configuration_handler() {
  not_in_xtrabackup(__func__);
}

Rpl_acf_configuration_handler::~Rpl_acf_configuration_handler() {
  not_in_xtrabackup(__func__);
}

bool Rpl_acf_configuration_handler::init() { not_in_xtrabackup(__func__); }

bool Rpl_acf_configuration_handler::send_channel_status_and_version_data(
    const std::string &, Rpl_acf_status_configuration::enum_key, int) {
  not_in_xtrabackup(__func__);
}

void Rpl_acf_configuration_handler::delete_channel_status(
    const std::string &, Rpl_acf_status_configuration::enum_key) {
  not_in_xtrabackup(__func__);
}

bool Rpl_acf_configuration_handler::send_table_data(Rpl_sys_table_access &) {
  not_in_xtrabackup(__func__);
}

bool Rpl_acf_configuration_handler::send_failover_data(Rpl_sys_table_access &) {
  not_in_xtrabackup(__func__);
}

void Rpl_acf_configuration_handler::reload_failover_channels_status() {
  not_in_xtrabackup(__func__);
}

bool Rpl_acf_configuration_handler::get_configuration(std::string &) {
  not_in_xtrabackup(__func__);
}

bool Rpl_acf_configuration_handler::set_configuration(
    const std::vector<std::string> &) {
  not_in_xtrabackup(__func__);
}

bool Rpl_acf_configuration_handler::
    force_my_replication_failover_channels_configuration_on_all_members() {
  not_in_xtrabackup(__func__);
}

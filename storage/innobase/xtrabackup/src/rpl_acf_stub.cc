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
sql/CMakeLists.txt. It satisfies the references from the replication code
linked into xtrabackup, so that protobuf and abseil do not have to be built,
linked or packaged. Functions that return a status report an error. */

#include "sql/rpl_async_conn_failover_configuration_propagation.h"

const std::vector<std::string> Rpl_acf_status_configuration::m_key_names{};

Rpl_acf_status_configuration::Rpl_acf_status_configuration() = default;

Rpl_acf_status_configuration::~Rpl_acf_status_configuration() = default;

std::string Rpl_acf_status_configuration::get_key_name(
    Rpl_acf_status_configuration::enum_key) {
  return {};
}

bool Rpl_acf_status_configuration::reset() { return true; }

void Rpl_acf_status_configuration::reload() {}

void Rpl_acf_status_configuration::delete_channel_status(
    const std::string &, Rpl_acf_status_configuration::enum_key) {}

void Rpl_acf_status_configuration::set_value_and_increment_version(
    const std::string &, Rpl_acf_status_configuration::enum_key, int,
    protobuf_replication_asynchronous_connection_failover::VariableStatusList
        &) {}

bool Rpl_acf_status_configuration::set(
    const protobuf_replication_asynchronous_connection_failover::
        VariableStatusList &) {
  return true;
}

bool Rpl_acf_status_configuration::set(
    const protobuf_replication_asynchronous_connection_failover::
        SourceAndManagedAndStatusList &) {
  return true;
}

void Rpl_acf_status_configuration::get(
    protobuf_replication_asynchronous_connection_failover::
        SourceAndManagedAndStatusList &) {}

Rpl_acf_configuration_handler::Rpl_acf_configuration_handler() = default;

Rpl_acf_configuration_handler::~Rpl_acf_configuration_handler() = default;

bool Rpl_acf_configuration_handler::init() { return true; }

bool Rpl_acf_configuration_handler::deinit() { return true; }

bool Rpl_acf_configuration_handler::receive(const char *, const unsigned char *,
                                            size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::receive_failover(const unsigned char *,
                                                     size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::receive_managed(const unsigned char *,
                                                    size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::receive_channel_status(
    const unsigned char *, size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::receive_failover_and_managed_and_status(
    const unsigned char *, size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::send(const char *, const char *, size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::send_failover(const char *, size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::send_managed(const char *, size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::send_channel_status(const char *, size_t) {
  return true;
}

bool Rpl_acf_configuration_handler::send_channel_status_and_version_data(
    const std::string &, Rpl_acf_status_configuration::enum_key, int) {
  return true;
}

void Rpl_acf_configuration_handler::delete_channel_status(
    const std::string &, Rpl_acf_status_configuration::enum_key) {}

bool Rpl_acf_configuration_handler::send_table_data(Rpl_sys_table_access &) {
  return true;
}

bool Rpl_acf_configuration_handler::send_failover_data(Rpl_sys_table_access &) {
  return true;
}

bool Rpl_acf_configuration_handler::send_managed_data(Rpl_sys_table_access &) {
  return true;
}

void Rpl_acf_configuration_handler::reload_failover_channels_status() {}

bool Rpl_acf_configuration_handler::get_configuration(std::string &) {
  return true;
}

bool Rpl_acf_configuration_handler::set_configuration(
    const std::vector<std::string> &) {
  return true;
}

bool Rpl_acf_configuration_handler::
    force_my_replication_failover_channels_configuration_on_all_members() {
  return true;
}

bool Rpl_acf_configuration_handler::set_failover_sources_internal(
    const protobuf_replication_asynchronous_connection_failover::
        SourceAndManagedAndStatusList &) {
  return true;
}

bool Rpl_acf_configuration_handler::set_failover_managed_internal(
    const protobuf_replication_asynchronous_connection_failover::
        SourceAndManagedAndStatusList &) {
  return true;
}

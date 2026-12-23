// SPDX-License-Identifier: GPL-3.0-or-later
// Cloud Islands against a self-hosted NPLN server (experimental). With [net] cloud_server = <ipv4> the game's NPLN names
// (*.npln.nintendo.net, *.npln.srv.nintendo.net) resolve to that address and its AF_INET stream and datagram sockets become real host
// TCP and UDP sockets. The game does its own TLS for gRPC; for the island upload and download it uses nn::ssl, and the runtime has no
// TLS yet, so that connection goes to a local plaintext-to-TLS gateway on 127.0.0.1:[net] cloud_gateway_port
// (docs/cloud-island/gateway.py). Nothing here contacts Nintendo: every name resolves to cloud_server or fails. Off without cloud_server.
// Account mode ([net] cloud_account_tls_port / cloud_account_plain_port): both kinds of connection go to the launcher's local account
// gateway on 127.0.0.1 instead, which presents the device certificate.
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "../net/vsock.h"
#include "network_host.h"

namespace nxrt::services::netsvc::cloud {

bool enabled();                 // [net] cloud_server is an IPv4 address
uint32_t server_ip();           // host order
uint16_t gateway_port();        // guest port 443 at server_ip connects to 127.0.0.1:this instead (0 = direct)
uint16_t storage_port();        // [net] cloud_storage_port: nn::ssl connections go to server_ip:this in plain HTTP (0 = use the gateway)
bool is_cloud_name(const std::string& host);
const std::vector<uint8_t>& ca_der();   // [net] cloud_ca: the DER certificate the game should trust (empty: no server is trusted)

// Account mode: where a connect to addr should really go (the server's port 443 -> the local account gateway); addr when not redirected.
vsock::Addr connect_target(int fd, vsock::Addr addr);
bool to_gateway(int fd);                                // swap an nn::ssl connection for one to the storage port or a gateway (before any data)
void patch_fiber_dispatch();                            // the SDK asks for its event descriptor right before it starts its fibers: call first

}  // namespace nxrt::services::netsvc::cloud

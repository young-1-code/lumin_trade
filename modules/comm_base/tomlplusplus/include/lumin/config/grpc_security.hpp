#pragma once

#include <fstream>
#include <iterator>
#include <string>

#include "lumin/config/env.hpp"

namespace lumin::config {

struct GrpcServerSecurity {
    std::string certificate_pem;
    std::string private_key_pem;
    std::string client_ca_pem;
    bool require_client_certificate = false;
    bool tls_enabled() const { return !certificate_pem.empty(); }
};

inline bool grpc_address_is_loopback(const std::string& address)
{
    const auto separator = address.rfind(':');
    std::string host = separator == std::string::npos ? address : address.substr(0, separator);
    if (host.size() >= 2 && host.front() == '[' && host.back() == ']') host = host.substr(1, host.size() - 2);
    return host == "127.0.0.1" || host == "localhost" || host == "::1";
}

inline bool load_grpc_server_security(const toml::table& document,
                                      const std::string& address,
                                      const std::string& token,
                                      GrpcServerSecurity& security,
                                      std::string& error)
{
    security = {};
    const auto certificate_file = string_value(document, "grpc_tls_cert_file");
    const auto key_file = string_value(document, "grpc_tls_key_file");
    const auto client_ca_file = string_value(document, "grpc_tls_client_ca_file");
    security.require_client_certificate = boolean_value(document, "grpc_tls_require_client_cert", false);
    if (certificate_file.empty() != key_file.empty()) {
        error = "gRPC TLS requires both grpc_tls_cert_file and grpc_tls_key_file";
        return false;
    }
    if ((!client_ca_file.empty() || security.require_client_certificate) && certificate_file.empty()) {
        error = "gRPC client certificate verification requires server TLS certificate/key";
        return false;
    }
    if (security.require_client_certificate && client_ca_file.empty()) {
        error = "grpc_tls_require_client_cert requires grpc_tls_client_ca_file";
        return false;
    }
    if (!address.empty() && !grpc_address_is_loopback(address)) {
        if (certificate_file.empty()) {
            error = "non-loopback gRPC requires TLS certificate/key; a token alone does not encrypt traffic";
            return false;
        }
        if (token.empty()) {
            error = "non-loopback gRPC requires grpc_token in addition to TLS";
            return false;
        }
    }
    auto read_pem = [&](const std::string& path, std::string& output, const char* marker) {
        if (path.empty()) return true;
        std::ifstream input(path, std::ios::binary);
        if (!input) {
            error = "cannot read gRPC TLS file: " + path;
            return false;
        }
        output.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
        if (input.bad() || output.find(marker) == std::string::npos) {
            error = "invalid gRPC TLS PEM file: " + path;
            return false;
        }
        return true;
    };
    return read_pem(certificate_file, security.certificate_pem, "-----BEGIN CERTIFICATE-----") &&
           read_pem(key_file, security.private_key_pem, "PRIVATE KEY-----") &&
           read_pem(client_ca_file, security.client_ca_pem, "-----BEGIN CERTIFICATE-----");
}

}  // namespace lumin::config

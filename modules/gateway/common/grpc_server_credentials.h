#pragma once

#include <memory>
#include <grpcpp/security/server_credentials.h>

#include "lumin/config/grpc_security.hpp"

namespace lumin::gw {

inline std::shared_ptr<grpc::ServerCredentials> grpc_server_credentials(const lumin::config::GrpcServerSecurity& security)
{
    if (!security.tls_enabled()) return grpc::InsecureServerCredentials();
    grpc::SslServerCredentialsOptions options;
    options.pem_key_cert_pairs.push_back({security.private_key_pem, security.certificate_pem});
    options.pem_root_certs = security.client_ca_pem;
    options.client_certificate_request = security.require_client_certificate
                                             ? GRPC_SSL_REQUEST_AND_REQUIRE_CLIENT_CERTIFICATE_AND_VERIFY
                                             : (security.client_ca_pem.empty()
                                                    ? GRPC_SSL_DONT_REQUEST_CLIENT_CERTIFICATE
                                                    : GRPC_SSL_REQUEST_CLIENT_CERTIFICATE_AND_VERIFY);
    return grpc::SslServerCredentials(options);
}

}  // namespace lumin::gw

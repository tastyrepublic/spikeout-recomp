// The certificate authorities for curl's TLS (the lobby, the update check). A curl built on OpenSSL looks
// where its build machine kept them; a download built on one Linux (the Steam Runtime's) and run on another (Fedora,
// openSUSE, SteamOS) or on macOS may keep them elsewhere: the first of the usual places that exists. Windows: curl
// uses the system's own store (Schannel), nothing to give. iOS (curl on mbedTLS, CMake SPIKEOUT_CURL_MBEDTLS): no
// file of them an app can read, so the app's own list, built in (assets/certs/cacert.pem).
#pragma once

#include <curl/curl.h>

#include <fstream>

#ifdef SPIKEOUT_CA_BUNDLE
#include "ui/assets.hpp"
#endif

namespace net {

inline void set_ca_file(CURL* c) {
#if defined(SPIKEOUT_CA_BUNDLE)
    // (curl copies it: CURL_BLOB_COPY, the blob itself only lives here)
    curl_blob blob{const_cast<unsigned char*>(ui::assets::ca_bundle_pem.data), ui::assets::ca_bundle_pem.size,
                   CURL_BLOB_COPY};
    curl_easy_setopt(c, CURLOPT_CAINFO_BLOB, &blob);
#elif !defined(_WIN32)
    static const char* const found = [] {
        for (const char* path : {"/etc/ssl/certs/ca-certificates.crt",                // Debian, Ubuntu, Arch, SteamOS
                                 "/etc/pki/tls/certs/ca-bundle.crt",                  // Fedora, RHEL
                                 "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem", // Fedora, RHEL (newer)
                                 "/etc/ssl/ca-bundle.pem",                            // openSUSE
                                 "/etc/ssl/cert.pem"})                                // macOS, Alpine
            if (std::ifstream(path)) return path;
        return static_cast<const char*>(nullptr);
    }();
    if (found) curl_easy_setopt(c, CURLOPT_CAINFO, found);
#else
    (void)c;
#endif
}

} // namespace net

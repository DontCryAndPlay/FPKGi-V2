#pragma once

#include "tls_policy.hpp"

#include <curl/curl.h>
#include <string>

// TLS options of every curl request (http.cpp, download.cpp): set right after CURLOPT_URL. Redirects keep the first URL's choice.
// The policy comes from the source set at start-up (main.cpp: the CA bundle written out of the package, the protected and opted-out
// hosts from the current config); without one, everything is verified against curl's default CAs (host tests).
void TlsSetPolicySource(TlsPolicy (*source)());
void TlsApply(CURL *handle, const std::string &url);

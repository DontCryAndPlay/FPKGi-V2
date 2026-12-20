#pragma once

#include <string>
#include <vector>

// PKG portal support (host from config.json PREFERENCES.APPLICATION.portalHost; none by default):
// per-type JSON lists at /c/<type>.json
// that need the device headers; package and cover URLs in them are signed/public and need none.
//
//   X-FPKGi-Device: first 32 hex chars of HMAC-SHA256(key "FPKGi-device-v1", raw 16-byte OpenPSID)
//   X-FPKGi-Key:    64 hex chars of the 32 random bytes kept in /data/FPKGi/device.key
//   User-Agent:     FPKGi/<version> (FW <x.yy>)
//
// The headers are only sent to the configured portal host, never to other servers (the key is a secret).

// Configured portal host (lowercase, without scheme, path or port), "" when none is set.
std::string PortalHost();
// A host is configured and the "Use PKG portal" setting is on.
bool PortalEnabled();

void PortalInit(); // reads/creates the device key and computes the device id (call after the jailbreak)

bool PortalIsPortalUrl(const std::string &url);
// Default portal JSON for a content kind (games, updates, dlc, apps), "" for other kinds.
std::string PortalJsonUrl(int kind);

std::string PortalUserAgent();
std::vector<std::string> PortalHeaders(); // "Name: value" lines, without the User-Agent
std::string PortalDeviceId();             // 32 hex, "" if the OpenPSID couldn't be read

// Turns a 403 body {"error": X, "device": "ABCD1234"} into a message for the screen.
std::string PortalErrorMessage(long httpCode, const std::string &body);

// Last portal problem, shown in the UI ("" when everything is fine).
void PortalSetStatus(const std::string &text);
std::string PortalStatus();

// Stable part of a signed package URL (/c/d/<device>/<expiry>/<signature>/<path>) -> "<path>".
std::string PortalStablePath(const std::string &url);

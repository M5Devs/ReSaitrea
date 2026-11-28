// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#ifndef RESAITREA_REDACT_H
#define RESAITREA_REDACT_H

#include <string>
#include <string_view>

namespace resaitrea {

// Returns `text` with the credentials that must never leave the machine
// replaced by "[redacted]": URL userinfo, stream keys on rtmp/rtmps/srt URLs,
// sensitive query parameters (token, key, secret, sig, ...), Bearer tokens,
// Authorization headers and PEM private key blocks.
//
// Used before anything is written to a crash report, a support log or a
// clipboard the user might paste somewhere public. It is deliberately
// conservative: a false positive only hides a harmless word, a false negative
// leaks a live stream key.
[[nodiscard]] std::string redact_secrets(std::string_view text);

// Convenience wrapper for the common single-URL case.
[[nodiscard]] std::string redact_url(std::string_view url);

}  // namespace resaitrea

#endif  // RESAITREA_REDACT_H

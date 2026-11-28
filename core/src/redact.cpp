// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/redact.h"

#include <regex>

namespace resaitrea {
namespace {

constexpr const char* kMarker = "[redacted]";

// Replaces group `secret_group` of every match with the marker and keeps all
// the other groups in order, so the surrounding context (scheme, host, app
// name, parameter name) survives in reports.
std::string replace_group(const std::string& text, const std::regex& pattern,
                          int secret_group) {
  std::string out;
  out.reserve(text.size());
  std::size_t last = 0;
  for (auto it = std::sregex_iterator(text.begin(), text.end(), pattern);
       it != std::sregex_iterator(); ++it) {
    const std::smatch& match = *it;
    out.append(text, last, static_cast<std::size_t>(match.position() - last));
    for (int group = 1; group < static_cast<int>(match.size()); ++group) {
      if (group == secret_group) {
        out += kMarker;
      } else {
        out += match[group].str();
      }
    }
    last = static_cast<std::size_t>(match.position() + match.length());
  }
  out.append(text, last, std::string::npos);
  return out;
}

}  // namespace

std::string redact_secrets(std::string_view text) {
  if (text.empty()) {
    return {};
  }
  std::string out(text);

  // user:password@host -> user:[redacted]@host on any scheme.
  out = replace_group(
      out, std::regex(R"(([a-zA-Z][a-zA-Z0-9+.-]*://)([^\s/@]+)(@))"), 2);

  // Stream keys: the last path segment of a publish URL. The app name (the
  // segment before it) is kept so support logs still show the destination.
  out = replace_group(
      out,
      std::regex(
          R"(((?:rtmp|rtmps|rtsp|srt|udp|tcp)://[^\s/]+/[^\s?#]*/)([^\s?#/]{4,}))",
          std::regex::icase),
      2);

  // Sensitive query parameters and bare key=value pairs.
  out = replace_group(
      out,
      std::regex(
          R"(((?:^|[\s?&#])[^\s=&#]*(?:token|access_token|api_key|apikey|auth|key|sig|signature|x-amz-signature|credential|password|pass|secret|session|jwt)[^\s=&#]*=)([^&\s"'#]+))",
          std::regex::icase),
      2);

  // Authorization headers, in both "Bearer x" and "Basic x" forms.
  out = replace_group(
      out,
      std::regex(R"((Authorization\s*:\s*[A-Za-z][A-Za-z0-9+.-]*\s+)([^\r\n]+))",
                 std::regex::icase),
      2);
  out = replace_group(out, std::regex(R"((Bearer\s+)([A-Za-z0-9._~+/=-]{8,}))"), 2);

  // A PEM private key pasted into a log keeps only its header line.
  out = replace_group(
      out,
      std::regex(
          R"((-----BEGIN [A-Z ]*PRIVATE KEY-----)([\s\S]*?-----END [A-Z ]*PRIVATE KEY-----))",
          std::regex::icase),
      2);

  return out;
}

std::string redact_url(std::string_view url) { return redact_secrets(url); }

}  // namespace resaitrea

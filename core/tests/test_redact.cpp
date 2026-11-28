// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (c) ReSaitrea contributors.

#include "resaitrea/redact.h"

#include <gtest/gtest.h>

#include <string>

namespace {

std::string redact(const std::string& text) {
  return resaitrea::redact_secrets(text);
}

}  // namespace

TEST(Redact, LeavesInnocentTextAlone) {
  const std::string text =
      "relay listening on ws://127.0.0.1:8080/stream, 3 outputs, drop=0";
  EXPECT_EQ(text, redact(text));
  EXPECT_EQ("", redact(""));
}

TEST(Redact, HidesTheTunnelToken) {
  EXPECT_EQ("wss://relay.example.com/stream?token=[redacted]",
            redact("wss://relay.example.com/stream?token=s3cret-value"));
  // A token in the middle of a query keeps the following parameters.
  EXPECT_EQ("ws://host:8080/stream?room=7&token=[redacted]&x=1",
            redact("ws://host:8080/stream?room=7&token=abc123&x=1"));
  EXPECT_EQ("token=[redacted]", redact("token=abc"));
}

TEST(Redact, HidesQueryParametersThatCarryCredentials) {
  for (const char* key : {"key", "api_key", "apikey", "secret", "sig",
                          "signature", "password", "auth", "access_token"}) {
    const std::string url = std::string("https://cdn.example.com/x?") + key + "=hunter2";
    const std::string scrubbed = redact(url);
    EXPECT_EQ(std::string::npos, scrubbed.find("hunter2")) << scrubbed;
    EXPECT_NE(std::string::npos, scrubbed.find("[redacted]")) << scrubbed;
  }
}

TEST(Redact, HidesUrlCredentials) {
  // The whole userinfo (user and password) and the publish key disappear;
  // host and app name stay, which is what makes the report diagnosable.
  EXPECT_EQ("rtmp://[redacted]@ingest.example.com/live/[redacted]",
            redact("rtmp://user:pa55@ingest.example.com/live/streamkey"));
  EXPECT_EQ("srt://[redacted]@relay.example.com:9000",
            redact("srt://user:pw@relay.example.com:9000"));
}

TEST(Redact, HidesRtmpStreamKeys) {
  // The app name survives, the publish key does not.
  EXPECT_EQ("rtmp://a.rtmp.youtube.com/live2/[redacted]",
            redact("rtmp://a.rtmp.youtube.com/live2/abcd-efgh-ijkl-mnop"));
  EXPECT_EQ("rtmps://live.example.com/app/[redacted]",
            redact("rtmps://live.example.com/app/stream-key-1234"));
  // A bare host with no key stays as it is.
  EXPECT_EQ("rtmp://live.example.com/app", redact("rtmp://live.example.com/app"));
  // A local file path is not a stream key.
  EXPECT_EQ("/var/lib/resaitrea/out.mp4", redact("/var/lib/resaitrea/out.mp4"));
}

TEST(Redact, HidesAuthorizationHeaders) {
  EXPECT_EQ("Authorization: Bearer [redacted]",
            redact("Authorization: Bearer eyJhbGciOiJIUzI1NiJ9.payload.sig"));
  EXPECT_EQ("Authorization: Basic [redacted]", redact("Authorization: Basic dXNlcjpwYXNz"));
  EXPECT_EQ("sent header Bearer [redacted] ok",
            redact("sent header Bearer abcdefghijklmnop ok"));
}

TEST(Redact, HidesPrivateKeyBlocks) {
  const std::string text =
      "key:\n-----BEGIN RSA PRIVATE KEY-----\nMIIEow...\n-----END RSA PRIVATE KEY-----\nend";
  const std::string scrubbed = redact(text);
  EXPECT_EQ(std::string::npos, scrubbed.find("MIIEow")) << scrubbed;
  EXPECT_NE(std::string::npos, scrubbed.find("[redacted]")) << scrubbed;
  EXPECT_NE(std::string::npos, scrubbed.find("end")) << scrubbed;
}

TEST(Redact, HandlesManySecretsInOneReport) {
  const std::string report =
      "url=wss://relay.example.com/stream?token=abc123\n"
      "out=rtmp://user:pw@ingest.example.com/live/KEYKEYKEYKEY\n"
      "Authorization: Bearer qqqqqqqqqqqq\n";
  const std::string scrubbed = redact(report);
  EXPECT_EQ(std::string::npos, scrubbed.find("abc123")) << scrubbed;
  EXPECT_EQ(std::string::npos, scrubbed.find("pw@")) << scrubbed;
  EXPECT_EQ(std::string::npos, scrubbed.find("KEYKEYKEYKEY")) << scrubbed;
  EXPECT_EQ(std::string::npos, scrubbed.find("qqqqqqqqqqqq")) << scrubbed;
  // The endpoints are still visible, which is what makes the report useful.
  EXPECT_NE(std::string::npos, scrubbed.find("relay.example.com")) << scrubbed;
  EXPECT_NE(std::string::npos, scrubbed.find("ingest.example.com")) << scrubbed;
}

TEST(Redact, RedactUrlIsTheSameOperation) {
  EXPECT_EQ("wss://host/stream?token=[redacted]",
            resaitrea::redact_url("wss://host/stream?token=abc"));
}

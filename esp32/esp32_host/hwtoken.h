/**************************************************************************
Per-unit API token, recognized but not derived
SPDX-License-Identifier: MIT

    token = base64url( HMAC-SHA256( seed, mac[6] ) )[0..23]

That is what every client sends.  What matters is WHERE the HMAC runs: on the
workstation, in tools/mkapitoken.py, never here.  This firmware carries only
SHA-256 of its own token, in the generated api_token.h.  So

  * no seed on the device  - reading one unit's flash does not yield a fleet;
  * no token on the device - it does not even yield THIS unit's;
  * still checkable        - hash what arrived, compare 32 bytes.

A 24-character base64url token carries 144 bits, and SHA-256 of it does not go
backwards, so there is nothing in the image worth extracting.

THE IMAGE IS UNIT-SPECIFIC, AND THAT IS DELIBERATE.  Run one board's image on
another and every gated route refuses.  Two things catch it, in the order they
happen: hwTokenImageMatchesBoard() says so at boot, and failing that
/api/ota/confirm is itself gated - so a mis-flashed image cannot be confirmed
and the revert window puts the previous one back without anyone intervening.

The MAC is not a secret.  It is broadcast in every frame and reported by the
status endpoint; the secrecy was always entirely in the seed, and the seed is
not here.
 **************************************************************************/
#pragma once

#include <Arduino.h>
#include <WiFi.h>
#include <mbedtls/sha256.h>

#include "api_token.h"

/* --------------------------------------------------------------------------
   One place to ask "is this request authorized", so no route can drift onto a
   different comparison.

   All 32 bytes are compared every time rather than bailing at the first
   difference.  The timing of a digest comparison is not really the exposure
   here - inverting SHA-256 would still be required to get a token out of a
   digest - but the careful version costs nothing, and the expensive mistake
   is writing memcmp and leaving the next reader to assume it was considered.
   -------------------------------------------------------------------------- */
static inline bool hwTokenOk(const String &given) {
  if (given.length() == 0) return false;

  uint8_t d[32];
  if (mbedtls_sha256((const uint8_t *)given.c_str(), given.length(), d, 0) != 0) {
    // Refuse rather than fall through.  A gated route that OPENS when hashing
    // is unavailable is worse than one that closes: this instrument can apply
    // a bias to a device somebody owns, and the safe failure is to do nothing.
    return false;
  }

  uint8_t diff = 0;
  for (size_t i = 0; i < sizeof(d); i++) {
    diff |= (uint8_t)(d[i] ^ API_TOKEN_SHA256[i]);
  }
  return diff == 0;
}

/* --------------------------------------------------------------------------
   Did anybody actually generate api_token.h, or is this the blanked example?

   api_token.h.example carries an all-zero digest.  An all-zero digest fails
   closed, because SHA-256 of nothing is not zero, so this exists only to say
   WHY every gated route is refusing - which is otherwise a silent and
   thoroughly confusing state to meet.
   -------------------------------------------------------------------------- */
static inline bool hwTokenConfigured(void) {
  uint8_t any = 0;
  for (size_t i = 0; i < sizeof(API_TOKEN_SHA256); i++) any |= API_TOKEN_SHA256[i];
  return any != 0;
}

/* --------------------------------------------------------------------------
   Is this image the one built for THIS board?

   The fingerprint is SHA-256(API_TOKEN_SHA256 || mac)[0:4], salted with the
   token digest rather than a bare SHA-256(mac): an unsalted MAC hash is
   recoverable by brute force, since an OUI plus three unknown octets is 2^24
   guesses, and this value ships inside every built .bin - an artifact that
   gets copied around.
   -------------------------------------------------------------------------- */
static inline bool hwTokenImageMatchesBoard(void) {
  uint8_t mac[6] = {0, 0, 0, 0, 0, 0};
  WiFi.macAddress(mac);

  // An all-zero MAC means the WiFi driver has not started yet.  Say nothing
  // rather than cry wolf - this only REPORTS on a mismatch, it does not gate
  // anything, so there is no reason for it to fail closed before it can know.
  if ((mac[0] | mac[1] | mac[2] | mac[3] | mac[4] | mac[5]) == 0) return true;

  uint8_t in[sizeof(API_TOKEN_SHA256) + 6];
  memcpy(in, API_TOKEN_SHA256, sizeof(API_TOKEN_SHA256));
  memcpy(in + sizeof(API_TOKEN_SHA256), mac, 6);

  uint8_t d[32];
  if (mbedtls_sha256(in, sizeof(in), d, 0) != 0) return true;   // cannot tell
  return memcmp(d, API_TOKEN_MAC_FP, sizeof(API_TOKEN_MAC_FP)) == 0;
}

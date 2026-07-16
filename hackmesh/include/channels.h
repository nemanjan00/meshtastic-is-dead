#pragma once
//
// Key + channel store — the source of encrypt/decrypt material. Two lists:
//   * keys: named PSKs. Decryption tries EVERY key against EVERY message.
//   * channels: name + header hash + a reference to a key by id.
// Persisted in NVS (Preferences), so both survive an app reflash.

#include <Arduino.h>

#include "hackmesh.pb.h"

namespace hm {

void storeBegin();  // load keys + channels from NVS (or seed defaults)

void keysGet(hackmesh_Keys *out);
void keysSet(const hackmesh_Keys &in);
void channelsGet(hackmesh_Channels *out);
void channelsSet(const hackmesh_Channels &in);

}  // namespace hm

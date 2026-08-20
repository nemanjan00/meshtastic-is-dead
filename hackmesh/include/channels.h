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

void wifiGet(hackmesh_WifiConfig *out);        // current WiFi config (from NVS)
void wifiGetPublic(hackmesh_WifiConfig *out);  // same, passwords cleared (for clients)
void wifiSet(const hackmesh_WifiConfig &in);   // persist WiFi config (empty field = keep)

// The device's own node identity (id + long/short name). Generated on first
// boot (random id, high bit set) and persisted; editable from any front-end.
void identityGet(hackmesh_Identity *out);
void identitySet(const hackmesh_Identity &in);  // persist (id 0 => keep current id)

void configSaveNVS();  // persist region+modem so they survive reboot/reflash

// Backup/restore the meaningful settings (identity, keys, channels, wifi,
// config) to /hackmesh-nvs.bin on the microSD — survives a reflash, portable
// between devices. Loop-task only (shared SPI). Restore best applied by reboot.
bool storeBackupSd();
bool storeRestoreSd();

}  // namespace hm

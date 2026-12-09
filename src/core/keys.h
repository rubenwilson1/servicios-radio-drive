// Claves de aplicacion (cliente OAuth de escritorio). No son secretos de usuario.
#pragma once
#include <string>
namespace srd_keys {
inline std::string dec(const unsigned char* d, size_t n) {
    static const unsigned char k[] = {0x5a,0x13,0x77,0xc1,0x2e};
    std::string s; for (size_t i = 0; i < n; i++) s += (char)(d[i] ^ k[i % sizeof(k)]); return s;
}
inline std::string googleId() { static const unsigned char d[] = {98,42,69,244,22,109,33,68,248,23,119,112,24,175,92,42,99,25,173,64,55,42,25,170,29,54,101,20,180,70,109,96,68,178,27,63,96,19,160,70,62,121,20,239,79,42,99,4,239,73,53,124,16,173,75,47,96,18,179,77,53,125,3,164,64,46,61,20,174,67}; return dec(d, sizeof(d)); }
inline std::string googleSecret() { static const unsigned char d[] = {29,92,52,146,126,2,62,35,242,22,9,70,64,184,102,31,107,49,130,107,40,62,70,240,75,9,112,45,152,27,34,68,6,185,91}; return dec(d, sizeof(d)); }
inline std::string dropboxKey() { return "jg0kb8y4qp6ha6n"; }
}

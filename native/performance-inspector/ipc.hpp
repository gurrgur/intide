// SPDX-License-Identifier: MIT
#pragma once
#include "model.hpp"
namespace inspector {
bool validate_packet(const Packet&,std::string& error);
class Ipc {
public:
 int fd=-1;
 std::string status;
 bool connect_inherited();
 // 1 packet, 0 would block, -1 closed/invalid.
 int receive(Packet&);
 ~Ipc();
};
}

#pragma once

#include "Protocol.h"

namespace DesktopProfile {
void Advance(uint32_t connection);
const char *Request(const DesktopProtocol::Profile &command, DesktopProtocol::ProfileState &reply, uint32_t connection, uint8_t api);
void BeforeReload();
void AfterReload();
}

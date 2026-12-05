#include "SocketSubsystem.h"

#if defined(_WIN32)
#include <WinSock2.h>

#include <mutex>

#include "plana/core/Types.h"
#endif

namespace plana::agent {

#if defined(_WIN32)
namespace {

std::mutex SocketSubsystemMutex;
u32 SocketSubsystemUsers = 0;

}  // namespace

bool AcquireSocketSubsystem() {
    std::scoped_lock Lock(SocketSubsystemMutex);
    if (SocketSubsystemUsers == 0) {
        WSADATA WsaData{};
        if (WSAStartup(MAKEWORD(2, 2), &WsaData) != 0) {
            return false;
        }
    }
    ++SocketSubsystemUsers;
    return true;
}

void ReleaseSocketSubsystem() {
    std::scoped_lock Lock(SocketSubsystemMutex);
    if (SocketSubsystemUsers > 0) {
        --SocketSubsystemUsers;
        if (SocketSubsystemUsers == 0) {
            (void)WSACleanup();
        }
    }
}
#else
bool AcquireSocketSubsystem() {
    return true;
}

void ReleaseSocketSubsystem() {}
#endif

}  // namespace plana::agent

// The connect-code server for Rollback N64 netplay (see
// Project64-core/N64System/Netplay/NetplayMatch.h). One small UDP program,
// no disk, no database:
//   ./netplay-server [port]      (default 51065)
// Build on Linux with build.sh next to this file.
#include "NetplayMatch.h"
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static volatile sig_atomic_t g_Stop = 0;

static void OnSignal(int)
{
    g_Stop = 1;
}

int main(int argc, char ** argv)
{
    int Port = argc > 1 ? atoi(argv[1]) : NetplayMatch::DefaultPort;
    if (Port <= 0 || Port > 65535)
    {
        fprintf(stderr, "usage: %s [port]\n", argv[0]);
        return 2;
    }
    signal(SIGINT, OnSignal);
    signal(SIGTERM, OnSignal);
    CMatchServer Server;
    if (!Server.Open((uint16_t)Port))
    {
        fprintf(stderr, "Could not open UDP port %d: %s\n", Port, Server.LastError().c_str());
        return 1;
    }
    printf("Rollback N64 connect-code server on UDP port %u (protocol %d)\n", Server.LocalPort(), NetplayMatch::Version);
    fflush(stdout);
    while (!g_Stop)
    {
        Server.Poll(100);
        std::vector<std::string> Log = Server.TakeLog();
        for (size_t i = 0; i < Log.size(); i++)
        {
            char Stamp[32];
            time_t Now = time(nullptr);
            strftime(Stamp, sizeof(Stamp), "%Y-%m-%d %H:%M:%S", gmtime(&Now));
            printf("%s UTC  %s  (%u open lobbies)\n", Stamp, Log[i].c_str(), (unsigned)Server.HostCount());
        }
        if (!Log.empty())
        {
            fflush(stdout);
        }
    }
    printf("Stopped\n");
    return 0;
}

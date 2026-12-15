// Unit tests for NetplayModel. Build and run from this folder:
//   g++ -std=c++14 -Wall -Wextra -I. ../NetplayModel.cpp NetplayModelTest.cpp -o NetplayModelTest && ./NetplayModelTest
#include "../NetplayModel.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_Failures = 0;
static int g_Checks = 0;

#define CHECK(expr)                                                \
    do                                                             \
    {                                                              \
        g_Checks++;                                                \
        if (!(expr))                                               \
        {                                                          \
            g_Failures++;                                          \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #expr); \
        }                                                          \
    } while (0)

using namespace Netplay;

static void TestNicknames()
{
    CHECK(IsValidNickname("Player"));
    CHECK(IsValidNickname("abc"));
    CHECK(IsValidNickname("ABCDEFGHIJ012345"));
    CHECK(!IsValidNickname("ab"));
    CHECK(!IsValidNickname("ABCDEFGHIJ0123456"));
    CHECK(!IsValidNickname("Gar rett"));
    CHECK(!IsValidNickname("Player!"));
    CHECK(!IsValidNickname("Jos\xc3\xa9"));
    CHECK(!IsValidNickname(""));
    CHECK(FilterNickname("Pl ay-er!") == "Player");
    CHECK(FilterNickname("Jos\xc3\xa9") == "Jos");
    CHECK(FilterNickname("ABCDEFGHIJ0123456789") == "ABCDEFGHIJ012345");
    CHECK(FilterNickname("<script>") == "script");
}

static void TestConnectCodes()
{
    CHECK(NormalizeConnectCode("PKMN-4821") == "PKMN-4821");
    CHECK(NormalizeConnectCode("pkmn4821") == "PKMN-4821");
    CHECK(NormalizeConnectCode(" pkmn - 4821 ") == "PKMN-4821");
    CHECK(NormalizeConnectCode("PKM-4821") == "");
    CHECK(NormalizeConnectCode("PKMN-482") == "");
    CHECK(NormalizeConnectCode("PKMN-48211") == "");
    CHECK(NormalizeConnectCode("PKMN--4821") == "");
    CHECK(NormalizeConnectCode("PK1N-4821") == "");
    CHECK(IsValidConnectCode("PKMN-4821"));
    CHECK(!IsValidConnectCode("pkmn-4821"));
    CHECK(!IsValidConnectCode(""));
}

static void MakeHeader(uint8_t * h, const char * Name)
{
    memset(h, 0, 0x40);
    h[0] = 0x80;
    h[1] = 0x37;
    h[2] = 0x12;
    h[3] = 0x40;
    // CRC1 0x03571182, CRC2 0x892FD06D (Pokemon Stadium 2 (U))
    const uint8_t Crc[8] = {0x03, 0x57, 0x11, 0x82, 0x89, 0x2F, 0xD0, 0x6D};
    memcpy(&h[0x10], Crc, 8);
    memset(&h[0x20], ' ', 20);
    memcpy(&h[0x20], Name, strlen(Name));
    h[0x3E] = 'E';
}

static void TestRomHeader()
{
    uint8_t z64[0x40], v64[0x40], n64[0x40];
    MakeHeader(z64, "POKEMON STADIUM 2");
    for (int i = 0; i < 0x40; i += 2)
    {
        v64[i] = z64[i + 1];
        v64[i + 1] = z64[i];
    }
    for (int i = 0; i < 0x40; i += 4)
    {
        n64[i] = z64[i + 3];
        n64[i + 1] = z64[i + 2];
        n64[i + 2] = z64[i + 1];
        n64[i + 3] = z64[i];
    }
    const uint8_t * Images[3] = {z64, v64, n64};
    for (int i = 0; i < 3; i++)
    {
        RomHeaderInfo Info;
        CHECK(ParseRomHeader(Images[i], 0x40, Info));
        CHECK(Info.Crc1 == 0x03571182u);
        CHECK(Info.Crc2 == 0x892FD06Du);
        CHECK(Info.CountryCode == 'E');
        CHECK(Info.InternalName == "POKEMON STADIUM 2");
        CHECK(ClassifyStadium(Info.InternalName) == Game_Stadium2);
    }
    RomHeaderInfo Info;
    CHECK(!ParseRomHeader(z64, 0x3F, Info));
    uint8_t Junk[0x40] = {0};
    CHECK(!ParseRomHeader(Junk, 0x40, Info));

    CHECK(ParseRomHeader(z64, 0x40, Info));
    CHECK(RomDisplayName(Info) == "Pokemon Stadium 2 (U)");
    CHECK(RomIniKey(Info) == "03571182-892FD06D-C:45");
    CHECK(ClassifyStadium("POKEMON STADIUM") == Game_Stadium1);
    CHECK(ClassifyStadium("POKEMON STADIUM G&S") == Game_Stadium2);
    CHECK(ClassifyStadium("SUPER MARIO 64") == Game_NotStadium);
    CHECK(IsNetplayGame(Info));
    RomHeaderInfo Other = Info;
    // Pokemon Stadium (U) (V1.2): CRC 9C8FB2FA-9B84A09B, country 'E'
    Other.InternalName = "POKEMON STADIUM";
    Other.Crc1 = 0x9C8FB2FAu;
    Other.Crc2 = 0x9B84A09Bu;
    CHECK(IsNetplayGame(Other));
    CHECK(RomDisplayName(Other) == "Pokemon Stadium (U)");
    CHECK(RomIniKey(Other) == "9C8FB2FA-9B84A09B-C:45");
    Other.CountryCode = 'P';
    CHECK(IsNetplayGame(Other));
    // The Japanese 1998 Stadium saves to SRAM, which netplay doesn't sync
    Other.CountryCode = 'J';
    CHECK(!IsNetplayGame(Other));
    Other.InternalName = "POKEMON STADIUM 2";
    CHECK(IsNetplayGame(Other));
    Other.InternalName = "SUPER MARIO 64";
    Other.CountryCode = 'E';
    CHECK(!IsNetplayGame(Other));
    // v2.1: Pokemon Puzzle League (U), CRC 19C553A7-A70F4B52, two players
    Other.InternalName = "PUZZLE LEAGUE N64";
    Other.Crc1 = 0x19C553A7u;
    Other.Crc2 = 0xA70F4B52u;
    CHECK(ClassifyStadium(Other.InternalName) == Game_PuzzleLeague);
    CHECK(IsNetplayGame(Other));
    CHECK(RomDisplayName(Other) == "Pokemon Puzzle League (U)");
    CHECK(RomIniKey(Other) == "19C553A7-A70F4B52-C:45");
    CHECK(MaxPlayersForGame(Game_PuzzleLeague) == 2);
    // Its own lag is 4 ticks: 3 ticks left to rollback, no delay floor
    CHECK(TuningFor(Game_PuzzleLeague).DelayFloor == 0 && TuningFor(Game_PuzzleLeague).RollbackFrames == 3);
    {
        // 60 ms ping: one way 30 ms = 2 ticks, plus one, minus three = 0
        std::vector<double> Pings(1, 60.0);
        CHECK(SuggestedInputDelay(Pings, TuningFor(Game_PuzzleLeague)) == 0);
        // 200 ms ping: 6 ticks one way, plus one, minus three = 4
        Pings[0] = 200.0;
        CHECK(SuggestedInputDelay(Pings, TuningFor(Game_PuzzleLeague)) == 4);
    }
    CHECK(MaxPlayersForGame(Game_Stadium2) == 4 && MaxPlayersForGame(Game_Stadium1) == 4);
    // Minigame Master 64 (current build): only its exact header is let in, and
    // the whole file is then checked against a SHA-256
    RomHeaderInfo Mgm;
    Mgm.InternalName = "MINIGAME MASTER 64";
    Mgm.Crc1 = 0x96503BA2u;
    Mgm.Crc2 = 0x4814B65Bu;
    Mgm.CountryCode = 'E';
    CHECK(ClassifyStadium(Mgm.InternalName) == Game_MinigameMaster);
    CHECK(IsNetplayGame(Mgm));
    CHECK(RomDisplayName(Mgm) == "Minigame Master 64");
    CHECK(RomIniKey(Mgm) == "96503BA2-4814B65B-C:45");
    CHECK(FileSha256ForGame(Game_MinigameMaster) == MinigameMasterSha256);
    CHECK(std::string(MinigameMasterSha256) == "be651df04f4525f743ba7fd4410cab9969aba2a546714bd5ce4113e6a5d90015");
    CHECK(FileSha256ForGame(Game_Stadium2) == nullptr && FileSha256ForGame(Game_Stadium1) == nullptr);
    RomHeaderInfo MgmOther = Mgm;
    MgmOther.Crc2 ^= 1; // another build of it
    CHECK(!IsNetplayGame(MgmOther));
    MgmOther = Mgm;
    MgmOther.InternalName = "MINIGAME MASTER"; // no "any name with Minigame Master" rule
    CHECK(!IsNetplayGame(MgmOther));
    MgmOther.InternalName = "MINIGAME MASTER 65";
    CHECK(!IsNetplayGame(MgmOther));
    {
        Sha256 Empty;
        CHECK(Empty.HexDigest() == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        Sha256 Abc;
        Abc.Update((const uint8_t *)"abc", 3);
        CHECK(Abc.HexDigest() == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        // A million 'a', fed in uneven pieces
        Sha256 Million;
        std::string Piece(977, 'a');
        size_t Left = 1000000;
        while (Left > 0)
        {
            size_t Take = Left < Piece.size() ? Left : Piece.size();
            Million.Update((const uint8_t *)Piece.data(), Take);
            Left -= Take;
        }
        CHECK(Million.HexDigest() == "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
        // 55, 56 and 64 bytes: the padding's edge cases
        Sha256 L55, L56, L64;
        std::string Zeros(64, '\0');
        L55.Update((const uint8_t *)Zeros.data(), 55);
        L56.Update((const uint8_t *)Zeros.data(), 56);
        L64.Update((const uint8_t *)Zeros.data(), 64);
        CHECK(L55.HexDigest() == "02779466cdec163811d078815c633f21901413081449002f24aa3e80f0b88ef7");
        CHECK(L56.HexDigest() == "d4817aa5497628e7c77e6b606107042bbba3130888c5f47a375e6179be789fbb");
        CHECK(L64.HexDigest() == "f5a5fd42d16a20302798ef6ed309979b43003d2320d9f0e8ea9831a92759fb4b");
    }
    {
        // .v64 and .n64 copies of a file hash the same as the .z64
        uint8_t Z[8] = {0x80, 0x37, 0x12, 0x40, 1, 2, 3, 4};
        uint8_t V[8] = {0x37, 0x80, 0x40, 0x12, 2, 1, 4, 3};
        uint8_t N[8] = {0x40, 0x12, 0x37, 0x80, 4, 3, 2, 1};
        CHECK(DetectRomByteOrder(Z, 8) == RomOrder_Z64 && DetectRomByteOrder(V, 8) == RomOrder_V64 && DetectRomByteOrder(N, 8) == RomOrder_N64);
        CHECK(DetectRomByteOrder(Z, 3) == RomOrder_Unknown && DetectRomByteOrder(Z + 4, 4) == RomOrder_Unknown);
        RomToZ64Order(V, 8, RomOrder_V64);
        RomToZ64Order(N, 8, RomOrder_N64);
        CHECK(memcmp(Z, V, 8) == 0 && memcmp(Z, N, 8) == 0);
        RomToZ64Order(V, 8, RomOrder_Z64);
        CHECK(memcmp(Z, V, 8) == 0);
    }
    // With NETPLAY_TEST_MGM_ROM=path the real file (kept out of the repo) is
    // hashed the way the start screen does it
    const char * MgmPath = getenv("NETPLAY_TEST_MGM_ROM");
    if (MgmPath != nullptr && MgmPath[0] != '\0')
    {
        FILE * File = fopen(MgmPath, "rb");
        CHECK(File != nullptr);
        if (File != nullptr)
        {
            static uint8_t Buffer[1 << 16];
            Sha256 Hash;
            RomByteOrder Order = RomOrder_Unknown;
            size_t Read, Total = 0;
            while ((Read = fread(Buffer, 1, sizeof(Buffer), File)) > 0)
            {
                if (Total == 0)
                {
                    Order = DetectRomByteOrder(Buffer, Read);
                    RomHeaderInfo FromFile;
                    CHECK(ParseRomHeader(Buffer, Read, FromFile) && IsNetplayGame(FromFile) && ClassifyStadium(FromFile.InternalName) == Game_MinigameMaster);
                }
                RomToZ64Order(Buffer, Read, Order);
                Hash.Update(Buffer, Read);
                Total += Read;
            }
            fclose(File);
            CHECK(Total == 67108864);
            CHECK(Hash.HexDigest() == MinigameMasterSha256);
            printf("Minigame Master 64 file checked (%u bytes)\n", (unsigned)Total);
        }
    }
    CHECK(HasRomExtension("Stadium 2.Z64"));
    CHECK(HasRomExtension("a.v64"));
    CHECK(!HasRomExtension("a.sav"));
    CHECK(!HasRomExtension("z64"));
}

static void TestPicker()
{
    PickerStart s = ResolvePickerStart("C:\\Games\\", true, "C:\\Users\\a\\Documents\\", true);
    CHECK(s.Where == PickerStart::RememberedFolder && s.Folder == "C:\\Games\\");
    s = ResolvePickerStart("C:\\Gone\\", false, "C:\\Users\\a\\Documents\\", true);
    CHECK(s.Where == PickerStart::DocumentsFolder && s.Folder == "C:\\Users\\a\\Documents\\");
    s = ResolvePickerStart("", false, "C:\\Users\\a\\Documents\\", true);
    CHECK(s.Where == PickerStart::DocumentsFolder);
    s = ResolvePickerStart("C:\\Gone\\", false, "", false);
    CHECK(s.Where == PickerStart::ReportIssue);
    CHECK(FolderOfFile("C:\\Games\\Stadium 2.z64") == "C:\\Games\\");
    CHECK(FolderOfFile("Stadium 2.z64") == "");
}

static CompatInfo MakeInfo()
{
    CompatInfo Info;
    Info.Nickname = "Host";
    Info.EmulatorVersion = "4.0.0.1";
    Info.GfxPlugin = LockedGfxPlugin;
    Info.RomCrc1 = 0x03571182;
    Info.RomCrc2 = 0x892FD06D;
    Info.RomName = "Pokemon Stadium 2 (U)";
    SyncedSetting a = {"CounterFactor", "Counter factor", "1"};
    SyncedSetting b = {"CpuType", "CPU core", "Recompiler"};
    Info.Settings.push_back(a);
    Info.Settings.push_back(b);
    return Info;
}

static void TestCompatibility()
{
    CompatInfo Host = MakeInfo(), Joiner = MakeInfo();
    CompatResult r = CheckCompatibility(Host, Joiner);
    CHECK(r.CanPlay() && !r.NeedsMatchPopup());

    Joiner.Settings[0].Value = "2";
    r = CheckCompatibility(Host, Joiner);
    CHECK(r.CanPlay() && r.NeedsMatchPopup());
    CHECK(r.Changes.size() == 1);
    CHECK(r.Changes[0].Label == "Counter factor" && r.Changes[0].Yours == "2" && r.Changes[0].Host == "1");

    Joiner.Settings.pop_back();
    r = CheckCompatibility(Host, Joiner);
    CHECK(r.Changes.size() == 2 && r.Changes[1].Yours == "(not set)");

    Joiner = MakeInfo();
    Joiner.RomCrc2 ^= 1;
    Joiner.Settings[0].Value = "2";
    r = CheckCompatibility(Host, Joiner);
    CHECK(!r.CanPlay() && !r.NeedsMatchPopup());
    CHECK(r.Blockers.size() == 1 && r.Blockers[0].find("03571182-892FD06D") != std::string::npos);

    Joiner = MakeInfo();
    Joiner.EmulatorVersion = "4.0.0.2";
    Joiner.GfxPlugin = "GFX\\Project64-Video.dll";
    r = CheckCompatibility(Host, Joiner);
    CHECK(r.Blockers.size() == 2);
}

static void TestOverrides()
{
    CompatInfo Host = MakeInfo(), Joiner = MakeInfo();
    Joiner.Settings[0].Value = "2";
    std::vector<SyncedSetting> Local = Joiner.Settings;
    SessionOverrides o;
    o.Apply(Host.Settings, Local);
    CHECK(o.Active() && Local[0].Value == "1");
    o.Apply(Host.Settings, Local); // a second apply must not lose the joiner's own values
    o.Restore(Local);
    CHECK(!o.Active() && Local[0].Value == "2");
    o.Restore(Local);
    CHECK(Local[0].Value == "2");
}

static void TestInputDelay()
{
    CHECK(ClampInputDelay(-1) == 0);
    CHECK(ClampInputDelay(2) == 2);
    CHECK(ClampInputDelay(99) == InputDelayMax);
    CHECK(SuggestedInputDelay(std::vector<double>()) == InputDelayDefault);
    CHECK(SuggestedInputDelay(std::vector<double>(1, 5)) == InputDelayDefault);  // same house
    CHECK(SuggestedInputDelay(std::vector<double>(1, 63)) == InputDelayDefault); // a two-home match: rollback covers it
    CHECK(SuggestedInputDelay(std::vector<double>(1, 150)) == 3);                // far apart: 75 ms one way
    {
        std::vector<double> Three;
        Three.push_back(60);
        Three.push_back(20);
        Three.push_back(60);
        CHECK(SuggestedInputDelay(Three) == InputDelayDefault); // joiner to joiner: 60 ms one way
        Three.push_back(140);
        CHECK(SuggestedInputDelay(Three) == InputDelayDefault); // 70 ms one way: rollback covers it
        Three.push_back(240);
        CHECK(SuggestedInputDelay(Three) == 5); // 120 ms one way
        Three.push_back(400);
        CHECK(SuggestedInputDelay(Three) == 5); // capped, one higher for groups
    }
    {
        std::vector<double> Two(1, 400);
        CHECK(SuggestedInputDelay(Two) == 4); // two players: capped at 4
    }
    // Per game: the Stadium games show a press 5 ticks after reading it at
    // the soonest, so 4 ticks of lag are left to rollback and there is no
    // floor of 2
    {
        const GameTuning Stadium = TuningFor(Game_Stadium2);
        CHECK(TuningFor(Game_Stadium1).DelayFloor == 0 && Stadium.DelayFloor == 0 && Stadium.RollbackFrames == 4);
        CHECK(TuningFor(Game_NotStadium).DelayFloor == InputDelayDefault);
        CHECK(TuningFor(Game_MinigameMaster).DelayFloor == 0 && TuningFor(Game_MinigameMaster).RollbackFrames == 4);
        CHECK(SuggestedInputDelay(std::vector<double>(), Stadium) == 0);
        CHECK(SuggestedInputDelay(std::vector<double>(1, 5), Stadium) == 0);
        CHECK(SuggestedInputDelay(std::vector<double>(1, 63), Stadium) == 0);  // a two-home match
        CHECK(SuggestedInputDelay(std::vector<double>(1, 110), Stadium) == 0); // 55 ms one way: 3 + 1 ticks
        CHECK(SuggestedInputDelay(std::vector<double>(1, 150), Stadium) == 2); // 75 ms one way
        CHECK(SuggestedInputDelay(std::vector<double>(1, 400), Stadium) == 4); // capped
    }
}

static void TestAutoDelaySettles()
{
    AutoDelayState State;
    CHECK(SettleAutoDelay(State, 2, 2, 0) == 2);
    // One slow ping: 3 for a moment, then back to 2 -> no change
    CHECK(SettleAutoDelay(State, 3, 2, 1000) == 2);
    CHECK(SettleAutoDelay(State, 3, 2, 2000) == 2);
    CHECK(SettleAutoDelay(State, 2, 2, 2500) == 2);
    CHECK(SettleAutoDelay(State, 3, 2, 3000) == 2);
    CHECK(SettleAutoDelay(State, 3, 2, 6000) == 2); // held 3 s only
    CHECK(SettleAutoDelay(State, 3, 2, 7000) == 3); // held 4 s: take it
    CHECK(SettleAutoDelay(State, 3, 3, 7100) == 3);
    // A new value starts its own wait
    CHECK(SettleAutoDelay(State, 4, 3, 8000) == 3);
    CHECK(SettleAutoDelay(State, 5, 3, 11000) == 3);
    CHECK(SettleAutoDelay(State, 5, 3, 14000) == 3);
    CHECK(SettleAutoDelay(State, 5, 3, 15000) == 5);
}

static void TestLobbyState()
{
    LobbyState s;
    CHECK(!CanToggleReady(s));
    s.PeerPresent = true;
    s.CompatChecked = true;
    CHECK(CanToggleReady(s));
    CHECK(!CanStartGame(s));
    s.LocalReady = true;
    s.PeerReady = true;
    CHECK(CanStartGame(s));
    CHECK(strcmp(ReadyButtonLabel(s), "Cancel ready") == 0);
    s.Blocked = true;
    CHECK(!CanToggleReady(s) && !CanStartGame(s));

    LobbyState j;
    j.Role = Role_Joiner;
    j.PeerPresent = true;
    j.CompatChecked = true;
    CHECK(!CanToggleReady(j)); // must accept the host's settings first
    j.SettingsMatched = true;
    CHECK(CanToggleReady(j));
    j.LocalReady = j.PeerReady = true;
    CHECK(!CanStartGame(j)); // only the host starts
    CHECK(strlen(ReadyButtonLongestLabel) >= strlen(ReadyButtonLabel(j)));
    j.Starting = true;
    CHECK(strlen(ReadyButtonLongestLabel) >= strlen(ReadyButtonLabel(j)));
}

static bool Inside(const LayoutRect & Inner, const LayoutRect & Outer)
{
    return Inner.Left >= Outer.Left && Inner.Top >= Outer.Top && Inner.Right <= Outer.Right && Inner.Bottom <= Outer.Bottom;
}

static bool Overlap(const LayoutRect & a, const LayoutRect & b)
{
    return a.Left < b.Right && b.Left < a.Right && a.Top < b.Bottom && b.Top < a.Bottom;
}

static void TestCombineJoiners()
{
    LobbyJoiner J[3];
    LobbyState s;
    s.Role = Role_Host;
    CombineJoiners(J, 3, s);
    CHECK(!s.PeerPresent && !CanToggleReady(s));
    // Two joiners here, one not checked yet
    J[0].Present = J[2].Present = true;
    J[0].CompatChecked = true;
    CombineJoiners(J, 3, s);
    CHECK(s.PeerPresent && !s.CompatChecked && !CanToggleReady(s));
    J[2].CompatChecked = true;
    CombineJoiners(J, 3, s);
    CHECK(CanToggleReady(s));
    s.LocalReady = true;
    J[0].Ready = true;
    CombineJoiners(J, 3, s);
    CHECK(!CanStartGame(s)); // the third player isn't ready
    J[2].Ready = true;
    CombineJoiners(J, 3, s);
    CHECK(CanStartGame(s));
    // Anyone blocked stops everyone
    J[2].Blocked = true;
    CombineJoiners(J, 3, s);
    CHECK(s.Blocked && !CanStartGame(s));
    // The blocked one leaves: the other two can play
    J[2] = LobbyJoiner();
    CombineJoiners(J, 3, s);
    CHECK(CanStartGame(s));
}

static void TestLobbyLayout()
{
    // 100%, 125%, 150%, 200% Windows scaling for MS Shell Dlg 8
    const DialogUnits Scales[] = {{6, 13}, {7, 16}, {9, 20}, {12, 26}};
    int Problems = 0;
    for (size_t s = 0; s < sizeof(Scales) / sizeof(Scales[0]); s++)
    {
        const DialogUnits & u = Scales[s];
        int MinW = u.X(LobbyMinWidthDlu), MinH = u.Y(LobbyMinHeightDlu);
        for (int w = MinW; w <= MinW * 3; w += 37)
        {
            for (int h = MinH; h <= MinH * 3; h += 41)
            {
                LobbyLayout L = ComputeLobbyLayout(w, h, u);
                LayoutRect Client;
                Client.Right = w;
                Client.Bottom = h;
                std::vector<NamedRect> Leaves = LobbyLeafControls(L);
                for (size_t i = 0; i < Leaves.size(); i++)
                {
                    const NamedRect & a = Leaves[i];
                    bool ok = a.Rect.Width() > 0 && a.Rect.Height() > 0 && Inside(a.Rect, Client);
                    if (a.Container >= 0)
                    {
                        // Inside the card, below its caption
                        LayoutRect Body = L.Card[a.Container];
                        Body.Top += u.Y(10);
                        ok = ok && Inside(a.Rect, Body);
                    }
                    else
                    {
                        for (int c = 0; c < MaxPlayers; c++)
                        {
                            ok = ok && !Overlap(a.Rect, L.Card[c]);
                        }
                    }
                    for (size_t j = i + 1; j < Leaves.size(); j++)
                    {
                        if (Overlap(a.Rect, Leaves[j].Rect))
                        {
                            ok = false;
                            if (Problems < 10)
                            {
                                printf("  overlap %s / %s at %dx%d scale %d\n", a.Name, Leaves[j].Name, w, h, (int)s);
                            }
                        }
                    }
                    if (!ok)
                    {
                        Problems++;
                    }
                }
                for (int c = 0; c < MaxPlayers; c++)
                {
                    for (int d = c + 1; d < MaxPlayers; d++)
                    {
                        Problems += Overlap(L.Card[c], L.Card[d]) ? 1 : 0;
                    }
                    Problems += Inside(L.Card[c], Client) ? 0 : 1;
                    Problems += L.Card[c].Width() == L.Card[0].Width() && L.Card[c].Height() == L.Card[0].Height() ? 0 : 1;
                }
                // 2 x 2: port 1 top left, port 2 top right, ports 3 and 4 below
                if (L.Card[0].Left >= L.Card[1].Left || L.Card[2].Left != L.Card[0].Left || L.Card[3].Left != L.Card[1].Left || L.Card[2].Top <= L.Card[0].Bottom ||
                    L.Card[3].Top != L.Card[2].Top)
                {
                    Problems++;
                }
                // Ready button fits its longest label (about 4 dlu per character plus padding)
                if (L.Ready.Width() < u.X((int)strlen(ReadyButtonLongestLabel) * 4 + 8))
                {
                    Problems++;
                }
                // A 16 character nickname fits without truncation
                if (L.Name[0].Width() < u.X(NicknameMaxLength * 4))
                {
                    Problems++;
                }
                // The save list keeps a usable height
                if (L.SaveList.Height() < u.Y(30))
                {
                    Problems++;
                }
            }
        }
    }
    CHECK(Problems == 0);

    // Below the minimum the layout stays at the minimum instead of squeezing
    DialogUnits u = {6, 13};
    LobbyLayout Small = ComputeLobbyLayout(100, 100, u), Min = ComputeLobbyLayout(u.X(LobbyMinWidthDlu), u.Y(LobbyMinHeightDlu), u);
    CHECK(Small.SaveList.Bottom == Min.SaveList.Bottom && Small.Leave.Right == Min.Leave.Right);
}

static void TestJoinText()
{
    CHECK(ParseJoinText("pkmn-4821").What == JoinTarget::ConnectCode);
    CHECK(ParseJoinText("pkmn-4821").Text == "PKMN-4821");
    CHECK(ParseJoinText("192.168.1.20").What == JoinTarget::Address);
    CHECK(ParseJoinText(" 192.168.1.20:51064 ").Text == "192.168.1.20:51064");
    CHECK(ParseJoinText("127.0.0.1:51064").What == JoinTarget::Address);
    CHECK(ParseJoinText("localhost").What == JoinTarget::Address);
    CHECK(ParseJoinText("my-pc.local:6000").What == JoinTarget::Address);
    CHECK(ParseJoinText("").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("1.2.3.4:").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("1.2.3.4:70000").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("1.2.3.4:0").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("a b/c").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("http://x").What == JoinTarget::Invalid);
    // Mistyped codes are not taken as addresses
    CHECK(ParseJoinText("PKMN-482").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("PKMN-48211").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("PKM-4821").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("pkmn").What == JoinTarget::Invalid);
    CHECK(ParseJoinText("LOCALHOST:51064").What == JoinTarget::Address);
}

static void TestGlidenSync()
{
    // Test PC setup: copies on in the profile, the shipped custom ini turns
    // them off for Stadium 2
    const std::string Main = "[General]\r\nversion=29\r\nprofile=User\r\n\r\n[User]\r\ngeneralEmulation\\enableCustomSettings=1\r\nframeBufferEmulation\\copyToRDRAM=2\r\nframeBufferEmulation\\copyDepthToRDRAM=2\r\n";
    const std::string Custom = "[POKEMON%20STADIUM]\nframeBufferEmulation\\copyDepthToRDRAM=0\n\n[POKEMON%20STADIUM%202]\nGood_Name=Pokemon Stadium 2 (E)(F)(G)(I)(J)(S)(U)\nframeBufferEmulation\\copyToRDRAM=0\nframeBufferEmulation\\copyDepthToRDRAM=0\n\n[POKEMON%20STADIUM%20G%26S]\nframeBufferEmulation\\copyToRDRAM=0\nframeBufferEmulation\\copyDepthToRDRAM=0\n";
    CHECK(GlidenSyncProblem(Main, Custom, "POKEMON STADIUM 2").empty());
    // Minigame Master 64: no GLideN64 entry of its own until the app writes one
    CHECK(!GlidenSyncProblem(Main, Custom, "MINIGAME MASTER 64").empty());
    CHECK(GlidenSyncProblem(Main, Custom + "\n[MINIGAME%20MASTER%2064]\nframeBufferEmulation\\copyToRDRAM=0\nframeBufferEmulation\\copyDepthToRDRAM=0\nframeBufferEmulation\\copyAuxToRDRAM=0\nframeBufferEmulation\\copyFromRDRAM=0\n", "MINIGAME MASTER 64").empty());
    CHECK(GlidenSyncProblem(Main, Custom, "POKEMON STADIUM G&S").empty());
    // Stadium 1's entry only turns off depth copies
    CHECK(GlidenSyncProblem(Main, Custom, "POKEMON STADIUM").find("color") != std::string::npos);
    CHECK(GlidenSyncProblem(Main, Custom, "POKEMON STADIUM").find("depth") == std::string::npos);
    // After the netplay app adds copyToRDRAM=0 to Stadium 1's entry (with the
    // Picture key it writes too), Stadium 1 passes
    const std::string Patched = "[POKEMON%20STADIUM]\nframeBufferEmulation\\copyDepthToRDRAM=0\nframeBufferEmulation\\nativeResFactor=0\nframeBufferEmulation\\copyToRDRAM=0\n";
    CHECK(GlidenSyncProblem(Main, Patched, "POKEMON STADIUM").empty());
    // Per-game settings off: the profile's copies apply
    std::string NoCustom = Main;
    NoCustom.replace(NoCustom.find("enableCustomSettings=1"), 22, "enableCustomSettings=0");
    CHECK(GlidenSyncProblem(NoCustom, Custom, "POKEMON STADIUM 2").find("color") != std::string::npos);
    // Missing files: GLideN64's defaults copy both
    CHECK(!GlidenSyncProblem("", "", "POKEMON STADIUM 2").empty());
    CHECK(GlidenSyncProblem("", Custom, "POKEMON STADIUM 2").empty());
    // Aux copies and copy-from-RDRAM count too
    CHECK(GlidenSyncProblem("[General]\nversion=7\n[User]\ngeneralEmulation\\enableCustomSettings=0\nframeBufferEmulation\\copyToRDRAM=0\nframeBufferEmulation\\copyDepthToRDRAM=0\nframeBufferEmulation\\copyFromRDRAM=1\n", "", "POKEMON STADIUM 2").find("from RDRAM") != std::string::npos);
    CHECK(GlidenSyncProblem("[General]\nversion=7\n[User]\ngeneralEmulation\\enableCustomSettings=0\nframeBufferEmulation\\copyToRDRAM=0\nframeBufferEmulation\\copyDepthToRDRAM=0\nframeBufferEmulation\\copyAuxToRDRAM=1\n", "", "POKEMON STADIUM 2").find("auxiliary") != std::string::npos);
    // Older ini without profiles
    CHECK(GlidenSyncProblem("[General]\nversion=7\n[generalEmulation]\nenableCustomSettings=0\n[frameBufferEmulation]\ncopyToRDRAM=0\ncopyDepthToRDRAM=0\n", "", "POKEMON STADIUM 2").empty());
    // Another profile is selected
    CHECK(GlidenSyncProblem("[General]\nprofile=Fast\n[User]\ngeneralEmulation\\enableCustomSettings=1\n[Fast]\ngeneralEmulation\\enableCustomSettings=0\nframeBufferEmulation\\copyToRDRAM=1\nframeBufferEmulation\\copyDepthToRDRAM=0\n", Custom, "POKEMON STADIUM 2").find("color") != std::string::npos);
    // Fits the 255-byte network string
    CHECK(GlidenSyncProblem("", "", "X").size() < 255);

    // Blocks the lobby on either side, and never shows in the match popup
    CompatInfo Host = MakeInfo(), Joiner = MakeInfo();
    Host.Settings.push_back(GlidenSyncSetting(""));
    Joiner.Settings.push_back(GlidenSyncSetting(""));
    CHECK(CheckCompatibility(Host, Joiner).CanPlay());
    Joiner.Settings.back() = GlidenSyncSetting("bad");
    CompatResult r = CheckCompatibility(Host, Joiner);
    CHECK(!r.CanPlay() && r.Blockers[0] == "Player 2: bad" && r.Changes.empty());
    Host.Settings.back() = GlidenSyncSetting("bad");
    Joiner.Settings.back() = GlidenSyncSetting("");
    r = CheckCompatibility(Host, Joiner);
    CHECK(!r.CanPlay() && r.Blockers[0] == "Host: bad" && r.Changes.empty());
}

static void TestCpuBuild()
{
    CompatInfo Host = MakeInfo(), Joiner = MakeInfo();
    Host.Settings.push_back(CpuBuildSetting(false, false));
    Joiner.Settings.push_back(CpuBuildSetting(false, false));
    CHECK(CheckCompatibility(Host, Joiner).CanPlay());
    CHECK(CheckCompatibility(Host, Joiner).Changes.empty());
    Joiner.Settings.back() = CpuBuildSetting(true, true);
    CompatResult r = CheckCompatibility(Host, Joiner);
    CHECK(!r.CanPlay() && r.Changes.empty());
    CHECK(r.Blockers[0].find("32-bit") != std::string::npos && r.Blockers[0].find("64-bit, interpreter only") != std::string::npos);
    // An older peer that doesn't send it isn't blocked by it
    Joiner.Settings.pop_back();
    CHECK(CheckCompatibility(Host, Joiner).CanPlay());
}

static void TestRejoinTicket()
{
    std::vector<uint8_t> Bytes, Back;
    for (int i = 0; i < 16; i++)
    {
        Bytes.push_back((uint8_t)(i * 17 + 3));
    }
    std::string Hex = BytesToHex(Bytes);
    CHECK(Hex.size() == 32 && HexToBytes(Hex, Back) && Back == Bytes);
    CHECK(!HexToBytes("abc", Back) && !HexToBytes("zz", Back) && HexToBytes("", Back) && Back.empty());

    RejoinTicket Ticket;
    Ticket.Token = Hex;
    Ticket.JoinText = "PKMN-4821";
    Ticket.RomPath = "C:\\Games\\N64\\Pokemon Stadium 2 (USA).z64";
    Ticket.Crc1 = 0x03571182;
    Ticket.Crc2 = 0x892FD06D;
    Ticket.SavedAt = 1796976000;
    SyncedSetting Setting;
    Setting.Key = "CounterFactor";
    Setting.Raw = 2;
    Ticket.Settings.push_back(Setting);
    Setting.Key = "RDRAMSize";
    Setting.Raw = 0x800000;
    Ticket.Settings.push_back(Setting);
    Setting.Key = "NotSent";
    Setting.HasRaw = false;
    Ticket.Settings.push_back(Setting);
    std::string Text = FormatRejoinTicket(Ticket);
    RejoinTicket Read;
    CHECK(ParseRejoinTicket(Text, Read));
    CHECK(Read.Token == Ticket.Token && Read.JoinText == Ticket.JoinText && Read.RomPath == Ticket.RomPath);
    CHECK(Read.Crc1 == Ticket.Crc1 && Read.Crc2 == Ticket.Crc2 && Read.SavedAt == Ticket.SavedAt);
    CHECK(Read.Settings.size() == 2 && Read.Settings[1].Key == "RDRAMSize" && Read.Settings[1].Raw == 0x800000 && Read.Settings[1].HasRaw);
    // Windows line ends read the same
    std::string Crlf;
    for (size_t i = 0; i < Text.size(); i++)
    {
        Crlf += Text[i] == '\n' ? std::string("\r\n") : std::string(1, Text[i]);
    }
    CHECK(ParseRejoinTicket(Crlf, Read) && Read.RomPath == Ticket.RomPath && Read.Settings.size() == 2);
    // An address works as the way back too
    Ticket.JoinText = "192.168.1.20:51064";
    CHECK(ParseRejoinTicket(FormatRejoinTicket(Ticket), Read) && Read.JoinText == Ticket.JoinText);
    // Broken tickets open nothing
    CHECK(!ParseRejoinTicket("", Read));
    CHECK(!ParseRejoinTicket("token=" + Hex + "\njoin=PKMN-4821\nrom=x.z64\ncrc=00000001-00000002\nsaved=5\n", Read)); // not marked
    RejoinTicket Bad = Ticket;
    Bad.Token = Hex.substr(0, 30);
    CHECK(!ParseRejoinTicket(FormatRejoinTicket(Bad), Read));
    Bad = Ticket;
    Bad.JoinText = "";
    CHECK(!ParseRejoinTicket(FormatRejoinTicket(Bad), Read));
    Bad = Ticket;
    Bad.RomPath = "";
    CHECK(!ParseRejoinTicket(FormatRejoinTicket(Bad), Read));
    Bad = Ticket;
    Bad.SavedAt = 0;
    CHECK(!ParseRejoinTicket(FormatRejoinTicket(Bad), Read));
    // Two hours, no more
    CHECK(RejoinTicketFresh(Ticket, Ticket.SavedAt) && RejoinTicketFresh(Ticket, Ticket.SavedAt + 7200));
    CHECK(!RejoinTicketFresh(Ticket, Ticket.SavedAt + 7201) && !RejoinTicketFresh(Ticket, Ticket.SavedAt - 1));
}

int main()
{
    TestGlidenSync();
    TestCpuBuild();
    TestJoinText();
    TestNicknames();
    TestConnectCodes();
    TestRomHeader();
    TestPicker();
    TestCompatibility();
    TestOverrides();
    TestInputDelay();
    TestAutoDelaySettles();
    TestLobbyState();
    TestCombineJoiners();
    TestLobbyLayout();
    TestRejoinTicket();
    printf("%d checks, %d failures\n", g_Checks, g_Failures);
    return g_Failures == 0 ? 0 : 1;
}

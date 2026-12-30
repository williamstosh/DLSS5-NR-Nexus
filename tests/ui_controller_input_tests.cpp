/*
 * Copyright (C) 2026
 * SPDX-License-Identifier: MIT
 */
// Run the actual Win32 Detours calls from separate modules; fake only the
// controller hardware. No game, virtual driver or virtual device is started.
#include <windows.h>
#include <Xinput.h>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
using StateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using KeyFn = DWORD(WINAPI*)(DWORD, DWORD, PXINPUT_KEYSTROKE);
using ReadFn = BOOL (*)(DWORD, XINPUT_STATE*);
using InitFn = BOOL (*)(HMODULE, HMODULE);
using CaptureFn = BOOL (*)(int);
using CaptureAtFn = BOOL (*)(int, uint64_t);
using TransactionFn = BOOL (*)();
using ShutdownFn = int (*)();
using DevFn = int (*)();
using NativeNavFn = void (*)(int, uint32_t);
using HandoffFn = void (*)(DWORD, uint32_t, uint32_t);
using SetPadFn = void (*)(DWORD, WORD, BYTE, BYTE, BOOL);
using SetKeyFn = void (*)(DWORD, WORD);
using ChordPollFn = void (*)(DWORD, uint32_t, uint32_t*);
using ChordResetFn = void (*)();
using ShortcutPollFn = void (*)(DWORD, const uint32_t*, uint32_t*);
using BindActionFn = void (*)(size_t, uint32_t);
using SwapConfirmBackFn = void (*)(BOOL);
using ReadActiveFn=void (*)(uint64_t,uint32_t*);
using ChordValidFn = BOOL (*)(uint32_t);
int checks = 0;
void Check(bool pass, const char* what) {
  std::printf("%s %s\n", pass ? "PASS" : "FAIL", what);
  ++checks;
  if (!pass) throw std::runtime_error(what);
}
bool Neutral(const XINPUT_STATE& s) {
  XINPUT_GAMEPAD empty{};
  return std::memcmp(&empty, &s.Gamepad, sizeof(empty)) == 0;
}
int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
  try {
    auto addon = LoadLibraryW(L".\\addon_probe.dll");
    Check(addon != nullptr, "addon fixture loaded");
    auto dev_mode = reinterpret_cast<DevFn>(GetProcAddress(addon, "FixtureDevMode"));
    Check(dev_mode != nullptr, "addon fixture reports actual compiled DEV mode");
    const auto dev = dev_mode();
    auto hardware = LoadLibraryW(L".\\xinput1_3.dll");
    Check(hardware != nullptr, "isolated substitute XInput DLL loaded");
    wchar_t path[MAX_PATH]{};
    GetModuleFileNameW(hardware, path, MAX_PATH);
    std::printf("fixture DLL %ls\n", path);
    auto state = reinterpret_cast<StateFn>(GetProcAddress(hardware, "XInputGetState"));
    auto stateex = reinterpret_cast<StateFn>(GetProcAddress(hardware, MAKEINTRESOURCEA(100)));
    auto key = reinterpret_cast<KeyFn>(GetProcAddress(hardware, "XInputGetKeystroke"));
    auto host = reinterpret_cast<ReadFn>(GetProcAddress(hardware, "TrustedHostRead"));
    auto init = reinterpret_cast<InitFn>(GetProcAddress(addon, "InitMockInput"));
    auto read = reinterpret_cast<ReadFn>(GetProcAddress(addon, "AddonRead"));
    auto capture = reinterpret_cast<CaptureFn>(GetProcAddress(addon, "MenuCapture"));
    auto shutdown = reinterpret_cast<ShutdownFn>(GetProcAddress(addon, "Shutdown"));
    auto capture_at = reinterpret_cast<CaptureAtFn>(GetProcAddress(addon, "MenuCaptureAt"));
    auto begin_transaction = reinterpret_cast<TransactionFn>(GetProcAddress(addon, "FixtureTransactionBegin"));
    auto abort_transaction = reinterpret_cast<TransactionFn>(GetProcAddress(addon, "FixtureTransactionAbort"));
    auto native_nav = reinterpret_cast<NativeNavFn>(GetProcAddress(addon, "FixtureNativeNavigation"));
    auto handoff = reinterpret_cast<HandoffFn>(GetProcAddress(addon, "FixtureHandoff"));
    auto set_pad = reinterpret_cast<SetPadFn>(GetProcAddress(hardware, "SetFixturePad"));
    auto set_key = reinterpret_cast<SetKeyFn>(GetProcAddress(hardware, "SetFixtureKey"));
    auto chord_reset = reinterpret_cast<ChordResetFn>(GetProcAddress(addon, "FixtureChordReset"));
    auto chord_begin = reinterpret_cast<ChordResetFn>(GetProcAddress(addon, "FixtureChordBeginBinding"));
    auto chord_poll = reinterpret_cast<ChordPollFn>(GetProcAddress(addon, "FixtureChordPoll"));
    auto chord_valid = reinterpret_cast<ChordValidFn>(GetProcAddress(addon, "FixtureChordValid"));
    auto shortcut_poll = reinterpret_cast<ShortcutPollFn>(GetProcAddress(addon, "FixtureShortcuts"));
    auto bind_action = reinterpret_cast<BindActionFn>(GetProcAddress(addon, "FixtureBindAction"));
    auto swap_confirm_back = reinterpret_cast<SwapConfirmBackFn>(GetProcAddress(addon, "FixtureSwapConfirmBack"));
    auto read_active=reinterpret_cast<ReadActiveFn>(GetProcAddress(addon,"FixtureReadActive"));
    Check(state && stateex && key && host && init && read && capture && shutdown && capture_at && begin_transaction && abort_transaction && native_nav && handoff
              && set_pad && set_key && chord_reset && chord_begin && chord_poll && chord_valid && shortcut_poll && bind_action && swap_confirm_back && read_active,
          "all production adapter and test caller entry points resolved");
    Check(init(addon, hardware), "mock API substituted only for hardware reader");
    const auto identity=reinterpret_cast<BOOL(*)()>(GetProcAddress(addon,"FixtureIdentityCases"));
    Check(identity&&identity(),"identity uses exact slot model, unique instance, no virtual or ambiguous match, manual layout override");
    XINPUT_STATE original{}, from_game{}, from_ordinal{}, from_addon{}, from_host{}, other{};
    XINPUT_KEYSTROKE stroke{};
    Check(state(0, &original) == ERROR_SUCCESS && original.Gamepad.wButtons == XINPUT_GAMEPAD_A && original.Gamepad.sThumbLX == 22000 && original.Gamepad.bLeftTrigger == 180, "game receives nonneutral actual payload before menu");
    const auto packet = original.dwPacketNumber;
    XINPUT_STATE cached_by_game = original;
    std::array<unsigned char, 5> state_head{}, stateex_head{}, key_head{};
    std::memcpy(state_head.data(), reinterpret_cast<void*>(state), 5);
    std::memcpy(stateex_head.data(), reinterpret_cast<void*>(stateex), 5);
    std::memcpy(key_head.data(), reinterpret_cast<void*>(key), 5);
    Check(read(0, &from_addon) && from_addon.Gamepad.wButtons == XINPUT_GAMEPAD_A, "production Read delivers hardware before menu");
    Check(begin_transaction(), "real Detours transaction is held by another caller");
    Check(!capture_at(0, 100), "busy transaction does not claim uninstalled controller hooks");
    Check(state(0, &from_game) == ERROR_SUCCESS && !Neutral(from_game), "busy attempt leaves actual unpatched game API unchanged");
    Check(abort_transaction(), "the competing transaction remains owned by its caller");
    Check(!capture_at(0, 1099), "retry retains the existing one-second refresh interval");
    Check(capture_at(0, 1100), "same XInput exports install after real transaction contention clears");
    Check(capture(0), "menu requests actual Capture");
    Check(std::memcmp(state_head.data(), reinterpret_cast<void*>(state), 5) != 0 && std::memcmp(stateex_head.data(), reinterpret_cast<void*>(stateex), 5) != 0 && std::memcmp(key_head.data(), reinterpret_cast<void*>(key), 5) != 0, "native Detours patched all three API entries");
    Check(state(0, &from_game) == ERROR_SUCCESS && Neutral(from_game), "game caller state is connected and neutral during menu");
    if (cached_by_game.dwPacketNumber != from_game.dwPacketNumber) cached_by_game = from_game;
    const bool packet_neutral = Neutral(cached_by_game);
    Check(stateex(0, &from_ordinal) == ERROR_SUCCESS && Neutral(from_ordinal), "ordinal-100 caller state neutral during menu");
    XINPUT_STATE repeated{};
    const auto captured_packet = from_game.dwPacketNumber;
    Check(state(0, &repeated) == ERROR_SUCCESS && Neutral(repeated) && repeated.dwPacketNumber == captured_packet && from_ordinal.dwPacketNumber == captured_packet, "repeated same physical state and ordinal route report stable captured packet");
    Check(read(0, &from_addon) && from_addon.Gamepad.wButtons == XINPUT_GAMEPAD_A && from_addon.Gamepad.sThumbLX == 22000, "production Read still receives nonneutral buttons and axes");
    Check(host(0, &from_host) && from_host.Gamepad.wButtons == XINPUT_GAMEPAD_A && from_host.dwPacketNumber == packet, "trusted host caller still receives nonneutral state and original packet");
    Check(state(1, &other) == ERROR_SUCCESS && other.Gamepad.wButtons == XINPUT_GAMEPAD_B && other.dwPacketNumber == 102, "uncaptured pad state and packet are unchanged");
    Check(state(3, &other) == ERROR_DEVICE_NOT_CONNECTED, "disconnected status passes through");
    Check(key(0, 0, &stroke) == ERROR_EMPTY && stroke.VirtualKey == 0, "captured game keystroke is consumed");
    Check(key(1, 0, &stroke) == ERROR_SUCCESS && stroke.UserIndex == 1 && stroke.VirtualKey == VK_PAD_B, "uncaptured game keystroke preserved");
    std::printf("PACKET_TRIPLET before=%lu during=%lu", packet, from_game.dwPacketNumber);
    if (packet == from_game.dwPacketNumber) std::printf(" WARNING same packet changed game-visible state");
    std::printf("\n");
    Check(!capture(-1), "menu exit releases captured slot");
    Check(state(0, &from_game) == ERROR_SUCCESS && std::memcmp(&original.Gamepad, &from_game.Gamepad, sizeof(XINPUT_GAMEPAD)) == 0, "physical button axes triggers restored without reconnect");
    std::printf("PACKET_EXIT after=%lu\n", from_game.dwPacketNumber);
    if (cached_by_game.dwPacketNumber != from_game.dwPacketNumber) cached_by_game = from_game;
    const bool packet_restored = std::memcmp(&cached_by_game.Gamepad, &original.Gamepad, sizeof(XINPUT_GAMEPAD)) == 0;
    const auto restored_packet = from_game.dwPacketNumber;
    const bool packet_diff = packet != captured_packet && captured_packet != restored_packet;
    std::printf("GAME_PACKET_CACHE neutral_after_open=%d restore_after_close=%d\n", packet_neutral, packet_restored);
    Check(stateex(0, &from_ordinal) == ERROR_SUCCESS && !Neutral(from_ordinal), "ordinal state restored");
    Check(state(0, &repeated) == ERROR_SUCCESS && !Neutral(repeated) && repeated.dwPacketNumber == from_game.dwPacketNumber && from_ordinal.dwPacketNumber == from_game.dwPacketNumber, "unchanged restored physical state has one stable game packet");
    Check(key(0, 0, &stroke) == ERROR_SUCCESS && stroke.VirtualKey == VK_PAD_A, "game key event restored");
    // Re-enter and release a different slot without changing hardware.
    Check(capture(1), "next menu captures second slot");
    Check(state(1, &other) == ERROR_SUCCESS && Neutral(other), "second slot neutral when captured");
    Check(state(0, &from_game) == ERROR_SUCCESS && !Neutral(from_game), "previous slot immediately unaffected");
    native_nav(1, 0);
    Check(host(0, &from_host) && from_host.Gamepad.wButtons == XINPUT_GAMEPAD_B && from_host.dwPacketNumber == 102, "only host logical slot zero receives selected slot one");
    Check(state(0, &from_game) == ERROR_SUCCESS && from_game.Gamepad.wButtons == XINPUT_GAMEPAD_A, "game slot zero remains original during host remap");
    Check(state(1, &other) == ERROR_SUCCESS && Neutral(other), "selected game slot one still isolated during native host navigation");
    native_nav(1, XINPUT_GAMEPAD_B);
    Check(host(0, &from_host) && from_host.Gamepad.wButtons == 0 && from_host.dwPacketNumber == 102, "host native input consumes the Nexus-level Back button without disconnecting");
    native_nav(-1, 0);
    Check(host(0, &from_host) && from_host.Gamepad.wButtons == XINPUT_GAMEPAD_A, "host slot zero restored when native navigation released");
    swap_confirm_back(TRUE);
    native_nav(1, 0);
    Check(host(0,&from_host) && from_host.Gamepad.wButtons == XINPUT_GAMEPAD_A,
        "swap maps physical right face button to host confirmation");
    Check(read(1,&from_addon) && from_addon.Gamepad.wButtons == XINPUT_GAMEPAD_B,
        "physical shortcut input stays correct with swapped menu face keys");
    Check(state(0,&from_game)==ERROR_SUCCESS && from_game.Gamepad.wButtons==XINPUT_GAMEPAD_A,
        "other live game slot is not remapped by the Nexus menu setting");
    native_nav(1,XINPUT_GAMEPAD_B);
    Check(host(0,&from_host) && from_host.Gamepad.wButtons == 0,
        "swapped physical confirmation is consumed before native remap");
    swap_confirm_back(FALSE);
    bind_action(0, XINPUT_GAMEPAD_A | 0x10000u);
    set_pad(1, XINPUT_GAMEPAD_A, 200, 100, TRUE);
    native_nav(1, 0);
    Check(host(0,&from_host) && from_host.Gamepad.wButtons == 0 && from_host.Gamepad.bLeftTrigger == 0,
        "native host cannot also activate a focused widget with a matching feature chord");
    Check(read(1,&from_addon) && from_addon.Gamepad.wButtons == XINPUT_GAMEPAD_A && from_addon.Gamepad.bLeftTrigger == 200,
        "shortcut matching on native host read preserves the actual physical sample");
    bind_action(0, 0);
    set_pad(1, XINPUT_GAMEPAD_B, 180, 0, TRUE);
    native_nav(-1, 0);
    // The closing press stays consumed, but unrelated gameplay inputs
    // immediately return after the menu releases Capture.
    handoff(1, XINPUT_GAMEPAD_B, XINPUT_GAMEPAD_B);
    Check(!capture(-1), "second close releases");
    Check(state(1, &other) == ERROR_SUCCESS && other.Gamepad.wButtons == 0
              && other.Gamepad.sThumbLX == 22000 && other.Gamepad.bLeftTrigger == 180,
        "held close B is consumed while game axes and triggers return immediately");
    Check(key(1, 0, &stroke) == ERROR_EMPTY && stroke.VirtualKey == 0, "closing B keystroke does not reach game");
    Check(read(1, &from_addon) && from_addon.Gamepad.wButtons == XINPUT_GAMEPAD_B, "raw sample still sees held B");
    Check(state(0, &from_game) == ERROR_SUCCESS && from_game.Gamepad.wButtons == XINPUT_GAMEPAD_A,
        "other controller is unaffected by the closing press");
    handoff(1, 0, 0);
    Check(state(1, &other) == ERROR_SUCCESS && other.Gamepad.wButtons == XINPUT_GAMEPAD_B, "a fresh B after physical release reaches game");
    Check(key(1, 0, &stroke) == ERROR_SUCCESS && stroke.VirtualKey == VK_PAD_B, "released closing latch no longer filters new B");
    // An actual native A activation happens before the next physical sample.
    // Its held press must not activate a second item on the new host.
    handoff(0, 0, XINPUT_GAMEPAD_A);
    native_nav(0, 0);
    Check(host(0, &from_host) && from_host.Gamepad.wButtons == 0, "native A consumed during owner transfer before the next sample");
    handoff(0, XINPUT_GAMEPAD_A, 0);
    Check(host(0, &from_host) && from_host.Gamepad.wButtons == 0, "held A remains consumed across the next host frame");
    handoff(0, 0, 0);
    Check(host(0, &from_host) && from_host.Gamepad.wButtons == XINPUT_GAMEPAD_A, "fresh A reaches native host after release");
    native_nav(-1, 0);
    // Analog inputs are sampled through the same real hardware-read adapter.
    constexpr uint32_t lt = 0x10000u, rt = 0x20000u, both = lt | rt;
    Check(chord_valid(48u) && chord_valid(0u) && chord_valid(both) && chord_valid(lt | XINPUT_GAMEPAD_A)
              && !chord_valid(lt) && !chord_valid(rt) && chord_valid(0x40001u) && !chord_valid(0x01000001u),
          "default, unbound, trigger-pair and mixed chord validity preserve digital domain");
    chord_reset();
    std::array<uint32_t, 4> probe{};
    const auto poll = [&](DWORD slot, uint32_t binding, WORD buttons, BYTE left, BYTE right, BOOL connected = TRUE) {
      set_pad(slot,buttons,left,right,connected);
      chord_poll(slot,binding,probe.data());
    };
    poll(0,both,0,0,0);
    poll(0,both,0,127,255);
    Check(probe[0]==rt && !probe[1], "partial LT stays below intentional chord press");
    poll(0,both,0,128,255);
    Check(probe[0]==both && probe[1] && probe[3]==0, "both physical analog trigger presses fire once without a duplicate widget edge");
    poll(0,both,0,115,255);
    Check(probe[0]==both && !probe[1], "held trigger jitter inside hysteresis does not repeat");
    poll(0,both,0,101,255);
    Check(probe[0]==rt && !probe[1], "LT release clears only LT");
    poll(0,both,0,128,255);
    Check(probe[1], "fresh trigger press fires after physical release");
    poll(0,both,0,128,255,FALSE);
    poll(0,both,0,255,255);
    Check(!probe[1], "held chord on controller change or reconnect does not toggle");
    poll(0,lt|XINPUT_GAMEPAD_A,0,0,0);
    poll(0,lt|XINPUT_GAMEPAD_A,XINPUT_GAMEPAD_A,180,0);
    Check(probe[1] && probe[3]==0, "mixed digital and analog chord triggers the normal shared edge");
    chord_begin();
    poll(0,both,XINPUT_GAMEPAD_A,180,0);
    Check(!probe[2], "binding begins only after original physical controls release");
    poll(0,both,0,0,0);
    poll(0,both,0,180,180);
    poll(0,both,0,115,180);
    Check(!probe[2], "binding remains held during analog jitter");
    poll(0,both,0,0,0);
    Check(probe[2]==both, "binding records both trigger bits on physical release");
    chord_begin();
    poll(0,both,0,0,0);
    poll(0,both,XINPUT_GAMEPAD_X,0,255);
    poll(0,both,0,0,0);
    Check(probe[2]==(rt|XINPUT_GAMEPAD_X), "binding records mixed chord through release");
    // All actions use one physical edge and preserve overlaps between distinct chords.
    chord_reset();
    std::array<uint32_t, 8> shortcuts{};
    const std::array<uint32_t, 8> configured{
        XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_LEFT_SHOULDER,
        XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_LEFT_SHOULDER,
        XINPUT_GAMEPAD_X | XINPUT_GAMEPAD_LEFT_SHOULDER,
        XINPUT_GAMEPAD_Y | XINPUT_GAMEPAD_LEFT_SHOULDER,
        XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_RIGHT_SHOULDER,
        XINPUT_GAMEPAD_B | XINPUT_GAMEPAD_RIGHT_SHOULDER,
        lt | rt, XINPUT_GAMEPAD_START | XINPUT_GAMEPAD_BACK};
    const auto multi = [&](uint32_t bits) {
      set_pad(0, static_cast<WORD>(bits), bits & lt ? 200 : 0, bits & rt ? 200 : 0, TRUE);
      shortcut_poll(0, shortcuts.data(), probe.data());
    };
    shortcuts = configured;
    multi(0);
    bool all = true;
    for (size_t i=0; i<shortcuts.size(); ++i) {
      multi(shortcuts[i]);
      all &= probe[0] == i + 1 && probe[1] == shortcuts[i] && probe[2] == 0;
      multi(shortcuts[i]);
      all &= probe[0] == 0;
      multi(0);
      all &= probe[0] == 0;
    }
    Check(all, "eight separate actions fire once including analog triggers and existing menu");
    shortcuts = {};
    shortcuts[0] = XINPUT_GAMEPAD_A | XINPUT_GAMEPAD_B;
    shortcuts[1] = shortcuts[0] | XINPUT_GAMEPAD_X;
    multi(0); multi(shortcuts[0]);
    Check(probe[0] == 0, "overlapping shorter chord waits for physical disambiguation");
    multi(shortcuts[1]);
    Check(probe[0] == 2, "expansion selects longer action instead of duplicate shorter action");
    multi(shortcuts[0]); multi(0);
    Check(probe[0] == 0, "release after longer action does not replay shorter");
    multi(shortcuts[0]); multi(0);
    Check(probe[0] == 1, "shorter combination alone remains usable");
    shortcuts[7] = shortcuts[0];
    shortcuts[1] = 0;
    multi(0); multi(shortcuts[0]);
    Check(probe[0] == 8, "externally duplicated combination deterministically fires only menu");
    shortcuts[7] = 0; multi(shortcuts[0]);
    Check(probe[0] == 0, "rebind while controls remain held does not execute the new action");
    multi(0); multi(shortcuts[0]);
    Check(probe[0] == 1, "fresh press works after rebind");
    set_pad(0,0,0,0,TRUE);set_pad(1,0,0,0,TRUE);
    read_active(3000,probe.data());
    Check(probe[0]==1&&!probe[2],"first connected device is idle baseline rather than a manufactured input edge");
    set_pad(1,XINPUT_GAMEPAD_A|XINPUT_GAMEPAD_RIGHT_SHOULDER,0,0,TRUE);
    read_active(3016,probe.data());
    Check(probe[0]==2&&probe[2]&&probe[3]==0,"operation on another connected pad transfers the actual first edge");
    read_active(3032,probe.data());
    Check(probe[0]==2&&!probe[2],"held controls do not repeat or switch the active device");
    set_pad(0,XINPUT_GAMEPAD_X,0,0,TRUE);
    read_active(3048,probe.data());
    Check(probe[0]==1&&probe[2],"new operation on first pad selects its real input");
    set_pad(0,0,0,0,FALSE);
    read_active(3064,probe.data());
    Check(probe[0]==2&&!probe[2],"disconnect selects a remaining controller without manufacturing a chord");
    set_pad(1,XINPUT_GAMEPAD_B,180,0,TRUE);
    // Only held chord inputs are filtered after close; other trigger/axis and
    // controller remain available to the real game call paths.
    set_pad(0,XINPUT_GAMEPAD_A,180,200,TRUE);
    handoff(0,XINPUT_GAMEPAD_A|lt,XINPUT_GAMEPAD_A|lt);
    Check(state(0,&from_game)==ERROR_SUCCESS && from_game.Gamepad.wButtons==0
              && from_game.Gamepad.bLeftTrigger==0 && from_game.Gamepad.bRightTrigger==200
              && from_game.Gamepad.sThumbLX==22000, "closing mixed chord filters LT and A, preserves RT and axis");
    set_key(0,VK_PAD_LTRIGGER);
    Check(key(0,0,&stroke)==ERROR_EMPTY, "closing LT key event is consumed");
    set_key(0,VK_PAD_RTRIGGER);
    Check(key(0,0,&stroke)==ERROR_SUCCESS && stroke.VirtualKey==VK_PAD_RTRIGGER, "unconsumed RT key event remains");
    Check(state(1,&other)==ERROR_SUCCESS && other.Gamepad.bLeftTrigger==180, "trigger handoff does not affect another controller");
    handoff(0,0,0);
    Check(state(0,&from_game)==ERROR_SUCCESS && from_game.Gamepad.bLeftTrigger==180
              && from_game.Gamepad.bRightTrigger==200 && from_game.Gamepad.wButtons==XINPUT_GAMEPAD_A,
          "physical release unlatches chord and restores next trigger input");
    set_key(0,0);
    set_pad(0,XINPUT_GAMEPAD_A,180,0,TRUE);
    Check(shutdown() == 0, "production Shutdown detached all installed detours");
    Check(std::memcmp(state_head.data(), reinterpret_cast<void*>(state), 5) == 0 && std::memcmp(stateex_head.data(), reinterpret_cast<void*>(stateex), 5) == 0 && std::memcmp(key_head.data(), reinterpret_cast<void*>(key), 5) == 0, "all original API prologues restored");
    FreeLibrary(addon);
    Check(state(0, &from_game) == ERROR_SUCCESS && !Neutral(from_game), "game reads original API after addon unload");
    FreeLibrary(hardware);
    Check(packet_neutral && packet_restored && packet_diff, "XInput packet-aware game sees neutral and actual restored state");
    std::printf("NR_RELEASE_PARITY ui-controller-input isolation game=neutral addon=physical host=physical other-slot=preserved disconnected=preserved key=filtered close=restored unload=original\n");
    std::printf("NR_RELEASE_PARITY ui-controller-input packets transitions=1 stable=1 cache_neutral=%d cache_restore=%d\n", packet_neutral, packet_restored);
    std::printf("NR_RELEASE_PARITY ui-controller-input retry busy=uninstalled refresh=attached\n");
    std::printf("NR_RELEASE_PARITY ui-controller-input native-navigation host=selected game=original blocked=back close=original\n");
    std::printf("NR_RELEASE_PARITY ui-controller-input held-handoff transfer=once close=consumed other-input=immediate release=fresh\n");
    std::printf("NR_RELEASE_PARITY ui-controller-input trigger-chords digital=preserved analog=held mixed=once capture=release handoff=isolated\n");
    std::printf("PASS case=ui-controller-input evidence=NATIVE_WIN32_DETOURS+MOCK_INPUT dev=%d\n", dev);
    std::printf("%d checks passed\n", checks);
    return 0;
  } catch (...) {
    return 1;
  }
}

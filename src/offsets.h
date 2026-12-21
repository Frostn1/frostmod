// offsets.h - MX Bikes function RVAs recovered by static RE (base 0x140000000).
//
// These are RVAs (offset from the module base). At runtime:
//     absolute = (uintptr_t)GetModuleHandleA("mxbikes.exe") + RVA
//
// The shipping exe is Steam-DRM (SteamStub) wrapped, but SteamStub decrypts
// .text in place at the same virtual addresses, so these RVAs match the running
// process. If a game update shifts them, use the AOB signature below instead.
#pragma once
#include <cstddef>   // size_t — the session-settings sizes below; frostmod.cpp gets it from
                     // windows.h, but offsets_test.cpp includes this header on its own.
#include <cstdint>

/// One step of the surgical content reload: replay of a single content-list rebuild
/// lifted out of the game's boot init. Two shapes, mirroring what the game itself does:
///
///   dir=0  SC  self-contained. The loader clears its own list globals and scans both
///              the game dir and the mods dir. Called as `fn(0, 0)` — it ignores args.
///   dir=1  DIR the *caller* zeroes three list globals inline, then calls the loader
///              once per directory: `fn(&"")` for the game dir, then `fn(&mods)`.
///
/// Which shape a given loader uses is a property of the build, not of the category —
/// MX Bikes inlines the per-dir dance into boot init for some categories, GP Bikes wraps
/// it inside the loader for all of them (so GP's table is entirely SC).
///
/// `what` names the content category the step rebuilds. It is logged immediately BEFORE
/// the step runs, and `Log()` reopens and closes the file per line, so when a step takes
/// the game down its name is the last thing in the log. That is the only way a crash
/// inside a replayed loader can be attributed: every step is SEH-guarded, so an ordinary
/// access violation is swallowed and the reload finishes — the failures that actually
/// kill the process (heap corruption's fail-fast, a fault on another thread) leave
/// nothing behind but the last line written. Optional: null means "unlabelled".
struct RLStep { uint8_t dir; uintptr_t z1, z2, z3, rva; const char* what; };

/// Does the content-load routine (`code`, `len` bytes loaded at `codeRva`) make a direct
/// `call rel32` to every step? The table was transcribed from those calls, so on the build
/// it belongs to they all are there. On any other build some are not, and replaying the
/// table calls into the middle of whatever moved: FrostMod 0.52.2 on beta21g found the
/// routine by the scanner's drift, passed the old "inside .text" check, and took the game
/// down on step 2 (0x1CE00) the moment MXB App asked for a reload after a track install.
inline bool StepsCalledFrom(const uint8_t* code, size_t len, uintptr_t codeRva,
                            const RLStep* steps, int count) {
    for (int s = 0; s < count; ++s) {
        bool called = false;
        for (size_t i = 0; i + 5 <= len && !called; ++i) {
            if (code[i] != 0xE8) continue;
            const int32_t rel = (int32_t)((uint32_t)code[i + 1] | (uint32_t)code[i + 2] << 8 |
                                          (uint32_t)code[i + 3] << 16 | (uint32_t)code[i + 4] << 24);
            called = codeRva + i + 5 + (intptr_t)rel == steps[s].rva;
        }
        if (!called) return false;
    }
    return true;
}

namespace mxb {

// ---- content loading (RE'd from IDA - see CHANGELOG 2026-07-05) ---------------
// KEY: MX Bikes reads content LIVE from disk every scan (no persistent pkz mount).
// A newly-dropped .pkz is already visible to a fresh scan; the game just runs the
// content scan ONCE at startup and the menus cache it. So "reload" = re-run the
// game's own content-load, NOT mount/replay anything.
//
// fcn.1400ef210 : the boot content-load + app-init routine (called once from
//   WinMain). Reads the mods folder, then for each content type clears its list
//   and rescans BOTH the game dir and the mods folder. Signature:
//     int64 __fastcall(int mode, int64, int64, int64)
//   WARNING: it also re-inits Steam/input/sound and transitions to the UI, so
//   calling it wholesale mid-game is heavy (a soft restart to the menu). Used as
//   the reload target for now; the surgical per-category loaders are safer (TODO).
constexpr uintptr_t RVA_CONTENT_INIT  = 0xef130;   // fcn.1400ef210

// fcn.140158be0 : generic VFS directory walker (out_status, dir, ext, out_buf).
//   Reads the filesystem live (findfirst + fopen each .pkz). We hook it only to
//   observe the boot scans ([capture]); it is NOT a reload target.
constexpr uintptr_t RVA_SCAN_FOLDER   = 0x158570;

// Reference-only RVAs kept for the opt-in --probe-mount diagnostic (see frostmod.cpp).
// These were part of the abandoned "mount the new .pkz" reload approach; the probe
// still uses them to observe how the game opens archives. NOT used by the reload.
constexpr uintptr_t RVA_REGISTRY_RESET = 0x158CD0;  // fcn.140159340 (restrict registry)
// Its prologue, read from a beta21g memory image whose scanner sits at RVA_SCAN_FOLDER:
// push rsi/r12/r14; sub rsp,0x160; mov rax,[rip+cookie]. Checked before it is hooked.
constexpr char SIG_REGISTRY_RESET[] =
    "\x40\x56\x41\x54\x41\x56\x48\x81\xEC\x60\x01\x00\x00\x48\x8B\x05";
constexpr char SIG_REGISTRY_RESET_MASK[] = "xxxxxxxxxxxxxxxx";
constexpr uintptr_t RVA_MOUNT_ONE_PKZ  = 0x15a370;  // fcn.14015a9e0 (6-arg .pkz iterator)
constexpr uintptr_t RVA_VFS_LOOKUP     = 0x1572B0;  // fcn.140157920
constexpr uintptr_t RVA_REG_BASE       = 0x396760;  // RegEntry* (0x20c each)
constexpr uintptr_t RVA_REG_COUNT      = 0x396754;  // int32 count

// Per-category content loaders live inside fcn.1400ef210 as repeated
//   { clear list globals; loader(gameDir); loader(modsDir); } blocks. The TRACK
//   list is qword_14109de98 (stride 1220, count dword_140f43298). The track loader is
//   the SC row 0x2460 of kReloadSteps (zeroes 0xF43298 and rebuilds the list); the
//   tracks-only refresh replays just that row (kTrackReloadRvas).
constexpr uintptr_t RVA_TRACK_LOADER  = 0x2460;
constexpr uintptr_t RVA_TRACK_COUNT   = 0xf43298;  // int32 track count (dword_140f43298)
// qword_14109de98 -> RVA 0x109de98. It's a QWORD *pointer* to the heap track array
// (count*1220 is far too big to be inline), so deref it before indexing. (Was
// mistranscribed as 0x1109de98 - an extra digit - which read as unmapped memory.)
constexpr uintptr_t RVA_TRACK_LIST    = 0x109de98; // qword: pointer to track array
constexpr int       TRACK_STRIDE      = 1220;      // 0x4C4 bytes per track entry
// Track entry field offsets, confirmed from the F9 [tracks] dump (all 85 entries):
//   +0x00 folder/id, +0x20 DISPLAY name, +0x60 short name, +0xB0 preview image.
// +0x33C is the "resolver name" fcn.1400BB510 compares against the session config's
// 2nd name (to be confirmed at runtime; may differ from +0x20 display).
constexpr int TRK_FOLDER = 0x00, TRK_NAME = 0x20, TRK_SHORT = 0x60, TRK_IMAGE = 0xB0;
constexpr int TRK_RESOLVER_NAME = 0x33C;

// ---- localhost/testing "switch to this track" (RE'd) ---------------------------
// fcn.1400BB510 loads the configured track + enters the testing session. It takes NO
// args: it reads the session name config at 0xE4B540 (+0x00 folder, +0x20 2nd name),
// name-matches it across the track array to re-derive the selected index (0x4CA3D4),
// then calls the data loader fcn.140005A20(ecx=index). So to switch tracks we WRITE
// the name config (folder + entry+0x33C) and call 0xBB510 - setting the index alone
// won't survive. HEAVY (disk I/O + heap + UI) -> game thread only, from menu context.
constexpr uintptr_t RVA_TRK_LOAD_ENTER  = 0xBB510; // fcn.1400BB510: load track + enter session
constexpr uintptr_t RVA_TRK_DATA_LOADER = 0x58F0;  // fcn.140005A20(ecx=index): data loader it calls
constexpr uintptr_t RVA_TRK_SEL_INDEX   = 0x4CA3D4;// int32 selected index (re-derived from name cfg)
constexpr uintptr_t RVA_TRK_SESSION_CFG = 0xE4B540;// name cfg: +0x00 folder, +0x20 2nd name

// ---- in-garage BIKE switcher (RE'd; analog of the track switcher) --------------
// In-game bike list: a QWORD *pointer* to a heap array of bike entries (deref before
// indexing). count is int32. Entry +0x00 = folder/ID (the field the loader
// _stricmp-matches); +0x4C0 = the string used to build  bikes\<name>\<name>.cfg .
// The class ([data] cat, e.g. "Classic MX1 OEM") lives in the entry's data block;
// its exact offset is TBD — Stage A (--bikecap) dumps an entry to find it.
constexpr uintptr_t RVA_BIKE_LIST   = 0xF4EDE8;  // qword: pointer to bike array
constexpr uintptr_t RVA_BIKE_COUNT  = 0xF48218;  // int32 bike count
constexpr int       BIKE_STRIDE     = 0x4334;    // 17204 bytes per bike entry
constexpr int       BIKE_FOLDER     = 0x000;     // folder/ID (matched by _stricmp)
constexpr int       BIKE_CFGNAME    = 0x4C0;     // string in bikes\<name>\<name>.cfg

// fcn.1400E4550 : the bike/session APPLY loader.  __fastcall(void* rcx, void* rdx).
//   Re-derives the selected index by name-matching entry+0x00 against a name held in
//   the descriptor (rdx), builds "%sbikes\%s\%s.cfg", loads the machine. Mirrors the
//   track loader's re-derive-by-name shape, but selection travels through the passed
//   descriptor (no fixed session-cfg global like tracks' 0xE4B540). Callers 0xE5632/0xE57A0.
constexpr uintptr_t RVA_BIKE_APPLY  = 0xE4560;
// AOB for the apply prologue (offset-drift resilience; the E8 rel32 is wildcarded):
//   40 53 56 57 41 57 B8 C8 20 00 00 E8 ?? ?? ?? ?? 48 2B E0 48 8B 05
constexpr char SIG_BIKE_APPLY[] =
    "\x40\x53\x56\x57\x41\x57\xB8\xC8\x20\x00\x00\xE8\x00\x00\x00\x00\x48\x2B\xE0\x48\x8B\x05";
constexpr char SIG_BIKE_APPLY_MASK[] = "xxxxxxxxxxxx????xxxxxx";

// AOB signature for the scanner prologue (fallback if RVA drifts across updates).
// 40 53 56 57 41 54 41 55 41 56 48 81 EC F8 07 00 00 48 8B 05 ?? ?? ?? ??
constexpr char SIG_SCAN_FOLDER[] =
    "\x40\x53\x56\x57\x41\x54\x41\x55\x41\x56\x48\x81\xEC\xF8\x07\x00\x00\x48\x8B\x05";
constexpr char SIG_SCAN_FOLDER_MASK[] = "xxxxxxxxxxxxxxxxxxxx";

// ============ MX Bikes networking / server browser (RE'd; base 0x140000000) ====
// The master server (master.mx-bikes.com, UDP 54200 = 0xD3B8) sends the list. The
// browser builds "working copy" entries (SB_Entry, stride 0x1D8) and a populate
// loop emits one row each. To hide spam/"ghost" servers we splice the populate
// loop: read the entry, and if serverfilter says hide, jump to the row-skip target
// (which keeps the game's counts consistent).
//
//   struct SB_Entry {                     // stride 0x1D8
//       ...                // +0x84  2-byte field (port/id); precedes the name
//       char name[...];    // +0x86  display name  (CONFIRMED by the read-only dump)
//       u32  maxplayers;   // +0xC8  capacity       (32/42/... - the CAP)
//       u32  players;      // +0xCC  current players (==0 => empty; the game's own
//                          //        hide-empty cmp at 0x0ABAB6 tests THIS field)
//       u32  ping;         // +0xDC  (0xFFFFFFFF => "---"; but UNRESOLVED at list-build
//                          //        time -> "---" for EVERY server here, so useless
//                          //        as a build-time filter signal. Name is the signal.)
//       u32  type_status;  // +0x100 category/status enum
//   };
//   struct SB_Connect { u64 host_lo; u64 host_hi; u16 port(+0x10); u8 flag(+0x12); };
//     (filled on JOIN, msg 0x385 -> RVA_SB_CONNECT_TARGET; flag = password/lock bit)

// ---- transport (UDP, ws2_32) ----
constexpr uintptr_t RVA_NET_RECVFROM_W   = 0x284D70; // recvfrom wrapper(sock rcx, buf rdx, len r8)
constexpr uintptr_t RVA_NET_SENDTO_W     = 0x284E30; // sendto wrapper
constexpr uintptr_t RVA_NET_RESOLVE_HOST = 0x285740; // host:port -> getaddrinfo
constexpr uintptr_t RVA_NET_DISPATCH     = 0x2846B0; // recv + per-peer dispatch
constexpr uintptr_t RVA_NET_PEER_BASE    = 0x3993B0; // peer/conn table base (stride 0x5B4)
constexpr uintptr_t RVA_NET_PEER_COUNT   = 0x3993AC; // peer count (cap 10)

// ---- master protocol (opcode/text) - the CLEAN filter point ----
// 0x2A10E0 handles master opcodes; its HOSTED case writes the server-list reply
// as TEXT into the blob at 0x9E3AE0. Hooking 0x2A10E0 (clean prologue + AOB) and
// editing that blob before the browser parses it lets us drop spam servers with
// no code cave. Blob is records via read_str (NUL/\n) + read_u32.
constexpr uintptr_t RVA_MP_MSG_HANDLER   = 0x2A1360; // client opcode handler; HOSTED = server-list reply
constexpr uintptr_t RVA_MP_REFRESH_DRV   = 0x2A6B10; // sends GETLIST to masters, 3000ms refresh timer
constexpr uintptr_t RVA_MP_ENDPOINT_ADD  = 0x2A85B0; // append MASTER endpoint (not game servers), cap 10
constexpr uintptr_t RVA_MP_ENDPOINT_BASE = 0x597560; // master endpoint array (stride 0x28, cap 10)
constexpr uintptr_t RVA_MP_ENDPOINT_CNT  = 0x3D8014; // master endpoint count
constexpr uintptr_t RVA_MP_LIST_BLOB     = 0x9E3AE0; // HOSTED payload text buffer (written by 0x2A10E0)
constexpr uintptr_t RVA_MP_STATE         = 0x9D7AA4; // 0 idle /1 requesting /2 connected /3 list-complete
constexpr uintptr_t RVA_MP_READ_INIT     = 0x283800; // reader: init
constexpr uintptr_t RVA_MP_READ_U32      = 0x2836F0; // reader: read_u32
constexpr uintptr_t RVA_MP_READ_STR      = 0x283A60; // reader: read_str (inline NUL/\n-terminated)

// ---- world session: the browser's own master login (RE'd 2026-09-16) ---------
// What actually prints "connection timeout". One global state machine drives the in-game
// browser's master connection; the idd_worldconnection dialog opens it through the command
// bus, polls it, and labels itself from what the poll says:
//
//   0x2A66F0 (bus 0x380) open in BROWSE mode - NO call site anywhere in the exe. The
//                        public master ignores a bare GETLIST, so the game never uses it.
//   0x2A7860 (bus 0x381) open in LOGIN mode  - the Steam-ticket login; what the browser
//                        actually calls, from 0x0ADDCD and 0x0EC03C.
//   0x2A79A0 (bus 0x382) poll -> (state, reason, text) for the dialog at 0x0AEA70.
//   0x2A7A10 (bus 0x386) LOGOUT + closesocket + free the record buffer + zero the block.
//
// Both openers begin `if (state > 1) return 1` (0x2A66FB, 0x2A789B) - while a session is
// live they send nothing at all. The login timeout at 0x2A727A trips at 0x1388 ms and puts
// the state back to 1 with reason 0; reason 0 with a finished state is exactly the
// cc_timeout the dialog prints at 0x0AEB86. So "connection timeout" means one specific
// thing: the master did not answer the LOGIN inside five seconds. A refusal takes the other
// path (0x2A6A14, reason 1) and shows the master's own words instead.
//
// 0x386 is the ONLY teardown - nothing else closes that socket, and it only bothers to send
// LOGOUT at state >= 4.
constexpr uintptr_t RVA_WORLD_STATE  = 0x3D7900; // 0 closed /1 idle /2 login sent /3 browse /4 in
constexpr uintptr_t RVA_WORLD_REASON = 0x3D7E6C; // 0 = nothing came back, 1 = the master spoke
// The source port the master socket binds (read as a u16 at 0x2A6716 / 0x2A78AB, written as
// a dword by the setter at 0x2A66E0). It lives OUTSIDE the 0x5D8 block 0x386 zeroes, so a
// teardown alone rebinds the same port; 0 reaches bind() unchecked and means "any".
constexpr uintptr_t RVA_WORLD_PORT   = 0x3D78F0;
constexpr int       CMD_WORLD_CLOSE  = 0x387;    // bus cmd: LOGOUT, close, free, zero
constexpr int       WORLD_STATE_MAX  = 4;        // a read above this means the offset is wrong

// ---- server browser UI state (.data) ----
constexpr uintptr_t RVA_SB_CONNECTED_FLAG = 0x4C8F20; // master/list ready (0/1)
constexpr uintptr_t RVA_SB_FILTER_FLAGS   = 0x4C8F44; // bit0 hide-empty, bit1 hide-full
constexpr uintptr_t RVA_SB_DISPLAY_COUNT  = 0x4C8F48; // filtered/displayed row count
constexpr uintptr_t RVA_SB_INFO_INDEX     = 0x4C8F54; // SERVERINFO index (-1)
constexpr uintptr_t RVA_SB_RAW_COUNT      = 0x4C8F58; // raw server count (loop bound)
constexpr uintptr_t RVA_SB_NAME_FILTER    = 0x4C8F60; // uppercased name-filter string
constexpr uintptr_t RVA_SB_SELECTED_INDEX = 0x4C8FC8; // selected row
constexpr uintptr_t RVA_SB_CONNECT_TARGET = 0xE53DE0; // connect OUTPUT/state (see below)

// ---- direct connect (FrostMod feature: JOIN a server by IP:port) --------------
// CORRECTED MODEL (capstone xref sweep, 2026-07-12 - r2's cached project returned 0xFF
// for these regions; capstone on the raw file is the source of truth). The earlier
// "fill 0xE53DE0 and call a connect fn" plan is DEAD:
//   * 0xE53DE0 is connect OUTPUT/state, NOT a settable input. All 29 code refs are
//     RESETS (6 writer sites store -1/0 sentinels: 0x5FEA9, 0x9210A, 0x921BF, 0xF0F8A,
//     0x111FB3, 0x11A374) or `lea &struct` pointer-passes. NO site LOADS its fields to
//     drive a socket, and the 16-byte +0x00 field is written only as raw bytes -> a
//     PACKED binary address (the resolved/connected addr), not an ASCII host you set.
//   * The browser JOIN writes a DIFFERENT struct at rbx+0xE54030 (mov [rbx+0xE54030],
//     ax @ 0x0AA3A8). "msg 0x385 fills 0xE53DE0" was a struct mix-up.
//   * The connection is initiated by the engine COMMAND BUS - a runtime fn-ptr at
//     [0x140566C48] - with command 0x389. The JOIN handler (~0x0F0Exx) does:
//         lea r8,  [rsp+0x200]     ; r8 = the REAL input (likely ASCII host / host:port)
//         lea rdx, [0x140E53DE0]   ; rdx = the OUTPUT target struct
//         mov ecx, 0x389           ; cmd id
//         call [0x140566C48]       ; -> eax (0 = fail -> struct reset)
//     Dispatch sites: 0x0F0FD3 (call instr 0x0F0FE7) and 0x0EEF63 (0x0EEF6F).
//   * Net layer, downstream of the bus (via the fn-ptr, NOT statically linkable):
//     resolve_host 0x2854E0 <- 0x28422E ; sendto 0x284BD0 <- 0x283DC0.
// Driving cmd 0x389 is NOT a cold call: it needs the LIVE bus + menu state (the handler
// validates the server's track vs the local track array [0x140F43298] first) and the
// correct r8. Open unknowns before we can dispatch: (a) the r8 param layout; (b) whether
// the bus can be driven outside the menu JOIN flow.
// NEXT STEP (x64dbg): bp 0x0F0FE7 (and 0x0EEF6F); on hit dump [r8], confirm rdx ==
// 0x140E53DE0, step over, dump 16B @ 0xE53DE0 (now the packed addr). That settles the
// input format. Until then direct connect is PREVIEW-only (parses + logs, no dispatch).
constexpr uintptr_t RVA_CMD_BUS_PTR   = 0x566C48; // [0x140566C48] engine command-bus fn-ptr
constexpr int       CMD_JOIN          = 0x38A;    // bus cmd id that initiates the connect
constexpr uintptr_t RVA_JOIN_DISPATCH = 0xF0F07;  // the `call [bus]` inside the JOIN handler
constexpr uint16_t  MXB_DEFAULT_PORT  = 54200;    // 0xD3B8; used when :port is omitted

// ---- the GHS handle pool: a crash we can actually stop (beta21e, 2026-09-16) ----
// WHAT THE POOL HOLDS (traced 2026-09-16): trainers. Every caller of the pool's open/read/
// close builds a trainer path - `%sprofiles\%s\trainers\%s_%s.trn`, `%strainers\%s.trn` -
// and one of them is the trainer screen itself (ID_ADD / ID_REMOVE / ID_ENABLE). None of
// the six are called by address: the game reaches them through its one dispatch pointer
// (RVA 0x120CC0, 971 jobs, ~11k call sites), where closing a trainer is job 907 (0x38B).
//
// WHERE A SECOND CLOSE COMES FROM: the trainer loader at 0x2016E closes the handle held in
// the global 0x109E0A4 on two exit paths (0x20734, 0x20C39) and never zeroes that global,
// then sets the "trainers are up" flag at 0xF3DB54. The tidy-up at 0x21500 later closes
// 0x109E0A4 again, plus 0xF3E244 and 0xF3DB4C with no check at all. So a trainer that
// fails to load can leave a stale handle behind for the tidy-up to close a second time -
// which is the shape of the "old trainers crash the game" reports.
// From a player's own crash line, not from a hunt: `access violation (0xC0000005) at
// mxbikes.exe+0x11D753, reading 0x0000000000000010`. That address is inside a small
// function that closes one entry of a ten-slot handle pool:
//
//   0x11D730  sub rsp,0x28
//             dec ecx                    ; handles are 1-based
//             cmp ecx,9 / ja out         ; out-of-range -> return 1
//             movsxd rbx,ecx
//             lea rdi,[0x140E4B380]      ; the ten slots
//             mov rcx,[rdi+rbx*8]        ; slot
//   0x11D753  mov rcx,[rcx+0x10]         ; <-- faults: the slot is already NULL
//             call 0x15B540              ; free the member
//             mov rcx,[rdi+rbx*8] / call ; free the object
//             mov qword [rdi+rbx*8],0    ; clear the slot
//
// So: closing a handle that was already closed (or never opened) is a null deref, and
// the game goes to desktop. The pool is GHS files - the allocator at 0x11D660 takes a
// free slot and fopen's "rb"/"wb", and 0x11DAB0 checks a three-byte "GHS" magic.
//
// It is an oversight rather than a design: its own siblings guard the identical read.
// 0x11D790, one function along and reached from the same bus dispatch, does
//   `mov rsi,[rsi+rax*8]; test rsi,rsi; je out` before touching the slot.
// The guard FrostMod installs does exactly what that sibling does, and returns the 1
// the function already returns for a handle that names no slot. Nothing else changes:
// a real handle goes to the game's own code untouched.
//
// The table address is NOT taken from RVA_GHS_TABLE at runtime - a data RVA does not
// move by the same delta as .text. It is decoded from the verified `lea` itself
// (LEA_DISP_OFF/LEA_END_OFF below), so the guard can only ever point at the pool this
// function really uses. RVA_GHS_TABLE is kept for the disassembler, and to check the
// decode landed where beta21e has it.
constexpr uintptr_t RVA_GHS_CLOSE      = 0x11D6B0;   // close(handle): the faulting fn
constexpr uintptr_t RVA_GHS_TABLE      = 0xE4B380;   // the ten slots (beta21e)
constexpr int       GHS_SLOTS          = 10;         // `cmp ecx,9` after the 1-based dec
constexpr size_t    GHS_LEA_DISP_OFF   = 0x1B;       // disp32 of the `lea` into the fn
constexpr size_t    GHS_LEA_END_OFF    = 0x1F;       // the byte after it: RIP for the disp
// The 27 fixed bytes above the disp32, which is wildcarded (it is the only part that
// moves when .data does). Unique in beta21e's .text.
constexpr char SIG_GHS_CLOSE[] =
    "\x48\x83\xEC\x28\xFF\xC9\x83\xF9\x09\x77\x43\x48\x89\x5C\x24\x30\x48\x63\xD9"
    "\x48\x89\x7C\x24\x20\x48\x8D\x3D\x00\x00\x00\x00";
constexpr char SIG_GHS_CLOSE_MASK[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxx????";

// ---- the trainer record: the biggest crash in the game (beta21e, 2026-09-17) ----
// `msvcr90.dll+0x36EDE`, 39% of all crash reports in the largest public sample (17,231 of
// 43,841) — a read AV in the CRT's bounded strnlen at track load, before you ride.
//
// TWO SAVERS THAT DISAGREE. The trainer-manager UI saver (0x1400E3BF0) copies three names into
// the record — bike at +0x48, series at +0x68, tyre at +0x88. The saver that runs when a
// session ends (0x140021010) copies the bike and jumps straight to +0xA8: the two `strcpy`
// loops for the series and the tyre are not there. Its record is a raw stack local
// (`sub rsp,0x7C8`, record at `rsp+0x40`) and the function has no `memset` anywhere, so
// everything from the end of the bike name to +0xA7 goes to disk as whatever the stack held.
//
// AND A RETURN VALUE NOBODY CHECKS. On load, 0x14002083F compares the series field against ""
// and calls the lookup at 0x140004350 when it isn't empty. That returns 1 WITHOUT writing its
// out-parameter on a miss, and 0x14002086F never tests it: it sign-extends the uninitialised
// `[rsp+0xB8]`, `imul`s by 0x234, adds the array base, and passes three pointers into that wild
// address to sprintf as `%s`. Either defect alone is survivable. Together they are the crash.
//
// WHAT WE HOOK. The GHS file layer, which in this build carries nothing but trainers — the
// loader has one caller and the saver has one, both reachable only from track load, session
// teardown and the trainer UI. Neither writes a checksum and neither has a length that depends
// on the bytes we touch, so a record can be corrected in flight.
constexpr uintptr_t RVA_GHS_LOAD = 0x11DA30;  // int(pool, path, tag, ver, dest, size) -> 0 ok
constexpr uintptr_t RVA_GHS_SAVE = 0x11DD90;  // int(pool, path, tag, ver, buf,  size)
// 16 bytes, stopping one short of the security cookie's RIP-relative displacement so nothing
// in the signature moves between builds. `40 55 57 41 54 41 55 41 56` is the three-push
// prologue the detour replaces.
constexpr char SIG_GHS_LOAD[] =
    "\x40\x55\x57\x41\x54\x41\x55\x41\x56\x48\x83\xEC\x50\x48\x8B\x05";
constexpr char SIG_GHS_LOAD_MASK[] = "xxxxxxxxxxxxxxxx";
// 31 bytes, ending on the 'GHS\0' the saver stamps into the header — self-identifying, and
// with no RIP-relative displacement in it at all.
constexpr char SIG_GHS_SAVE[] =
    "\x48\x89\x5C\x24\x18\x44\x89\x4C\x24\x20\x56\x48\x83\xEC\x30\xFF\xC9"
    "\x49\x8B\xD8\x4C\x8B\xCA\xC7\x44\x24\x40\x47\x48\x53\x00";
constexpr char SIG_GHS_SAVE_MASK[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";

// ---- the terrain sampler: the crash that ruins races (beta21e, 2026-09-17) ----
// Reported from outside: `mxbikes.exe+0x1F1923`, said to be about a fifth of all crashes
// and the one that takes a race down, hit "when crashing into a fence".
//
// 0x1F1923 is the first of four corner reads in a bilinear sample of the track's height
// grid, inside the function at 0x1F1720:
//
//   0x1F1732  mov  r9, [rcx+0x750]     ; the grid: 16-bit heights
//             test r9, r9 / jne        ; ...which IS null-checked, and returns 0
//   0x1F174C  movss xmm1, [rcx+0x764]  ; origin X   \
//             comiss xmm1, xmm3 / ja fail           |  four bounds checks against
//             ... [rcx+0x758] size X                |  the query position
//             ... [rcx+0x76C] origin Y              |
//             ... [rcx+0x75C] size Y               /
//   0x1F17BB  ecx  = [rcx+0x740] - 1   ; width  - 1
//   0x1F1813  r15d = [rbx+0x744] - 1   ; height - 1
//   0x1F1873  cvttss2si r11d, xmm3     ; x0 = (int)u
//   0x1F1888  cvttss2si r10d, xmm8     ; y0 = (int)v
//   0x1F1923  movsx ecx, word [r9 + rax*2]   ; heights[y0*stride + x0]  <-- faults
//
// Every bounds check is `comiss` + `ja`, and that pair is permissive of NaN: an unordered
// compare leaves CF=ZF=PF=1, so `ja` is not taken and a NaN query passes all four. Then
// `cvttss2si` of a NaN is 0x80000000, so x0 (or y0) becomes INT_MIN and the index walks
// gigabytes off the grid. The upper edge IS clamped (`cmp r11d, ecx` / `cmp r10d, r15d`,
// each only extending the +1 neighbour); nothing clamps the low side, because the float
// checks above were supposed to have.
//
// So the crash is not the heightmap. It is a position that is already NaN by the time it
// is asked about - which fits the report exactly: a violent collision produces a NaN, and
// wherever that NaN lands first decides the symptom. Into this function it is a crash to
// desktop; into a transform a moment earlier it is a black screen with the game still up.
//
// The guard is the function's own answer. It returns 1 having written three floats through
// its out-pointer, or 0 having written nothing - which is what it already returns for a
// grid that is null and for a position outside the map. A query that is not a position
// gets the same 0.
//
//   int32 f(void* obj /*rcx*/, void* a2 /*rdx*/, float out[3] /*r8*/,
//           float x /*xmm3*/, float y /*arg5, stack*/)
//
// arg3 is the out-pointer: the prologue homes r8 to [rsp+0x18] and the success path writes
// [rax], [rax+4], [rax+8] through it. arg5 is read at [rsp+0x170], which is entry [rsp+0x28]
// once the `push rbx` and `sub rsp,0x140` are accounted for.
constexpr uintptr_t RVA_TERRAIN_SAMPLE = 0x1F19A0;  // the bilinear height sample
constexpr uintptr_t RVA_TERRAIN_FAULT  = 0x1F1BA3;  // the corner read that faults, for the log
constexpr size_t    OFF_TERRAIN_GRID   = 0x750;     // qword: the 16-bit height grid, or null
constexpr size_t    OFF_TERRAIN_WIDTH  = 0x740;     // dword
constexpr size_t    OFF_TERRAIN_HEIGHT = 0x744;     // dword
// The prologue, 31 fixed bytes, no RIP-relative operand in it. Unique in beta21e's .text.
constexpr char SIG_TERRAIN_SAMPLE[] =
    "\x4C\x89\x44\x24\x18\x48\x89\x54\x24\x10\x53\x48\x81\xEC\x40\x01\x00\x00"
    "\x4C\x8B\x89\x50\x07\x00\x00\x48\x8B\xD9\x4D\x85\xC9";
constexpr char SIG_TERRAIN_SAMPLE_MASK[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
// The SIBLING sampler, with the same NaN-blind bounds checks: it reads a second grid
// (track +0x7A8, 4-byte cells) against the same origin and size. Same shape of call,
//   int32 f(void* track /*rcx*/, void* a2 /*rdx*/, void* a3 /*r8*/, float x /*xmm3*/,
//           float y /*arg5*/)
// returning 1 for "no answer" (no grid, off the map) and 0 when it answered - the opposite
// of 0x1F1720. A NaN faults at 0x1F1EFC (a player's dump, 2026-09-27). 0x1F5AC0 calls it
// first and bails on 1, so guarding this covers that caller's own grid read too.
// Map: game/terrain.c.
constexpr uintptr_t RVA_TERRAIN_SAMPLE2 = 0x1F1F90;
constexpr uintptr_t RVA_TERRAIN_FAULT2  = 0x1F217C;
// 38 fixed bytes, no RIP-relative operand. Unique in beta21e's .text.
constexpr char SIG_TERRAIN_SAMPLE2[] =
    "\x4C\x89\x44\x24\x18\x41\x57\x48\x81\xEC\xC0\x00\x00\x00\x48\x83\xB9\x50\x07"
    "\x00\x00\x00\x44\x0F\x29\x74\x24\x10\x4C\x8B\xFA\x44\x0F\x28\xF3\x4C\x8B\xD9";
constexpr char SIG_TERRAIN_SAMPLE2_MASK[] = "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
// ---- the sim step: where nantrap=1 arms its MXCSR trap (beta21e, 2026-10-08) ----
// 0x1BE8A0 is the sim loop: `idiv [0x396B48]` turns elapsed ms into a step count, then each
// step calls 0x1BE3A0 with dt = step * 0.001f (0x1BE917-0x1BE91E) and afterwards dispatches
// the plugin callbacks through [0x396B40]. 0x1BE3A0 is the step itself, and its only caller is
// 0x1BE91E, so wrapping it covers every physics step and keeps third-party plugin code out of
// the armed window. The bike sim (0x1ADA40, called at 0x1BE685) runs inside it.
//
//   int32 f(int32 slot /*ecx, 1..3*/, float dt /*xmm1*/)   ; returns 1 for a bad slot
//
// No ldmxcsr / stmxcsr anywhere in the exe, and no _controlfp/_statusfp import: the game
// never reads or sets MXCSR itself, so what the trap does to it is invisible to the game.
constexpr uintptr_t RVA_SIM_STEP = 0x1BE3E0;
// The prologue through the slot check, the ja's rel32 masked. Unique in beta21e's .text.
constexpr char SIG_SIM_STEP[] =
    "\x40\x55\x48\x83\xEC\x50\xFF\xC9\x0F\x29\x74\x24\x30\x0F\x28\xF1\x83\xF9\x02\x0F\x87"
    "\x00\x00\x00\x00\x48\x89\x5C\x24\x60\x48\x89\x74\x24\x68\x48\x89\x7C\x24\x70"
    "\x48\x63\xF9";
constexpr char SIG_SIM_STEP_MASK[] = "xxxxxxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxxxxxx";
// ---- the terrain sampler, called rather than guarded: MXB Coach's ground (2026-10-02) ----
// Read off a running beta21e on a licensed copy (read-only, nothing written), for the Coach's
// line on tracks it may not read from disk. 0x1F1720 in full:
//
//   int32 f(void* track /*rcx*/, float* height /*rdx*/, float normal[3] /*r8*/,
//           float x /*xmm3*/, float z /*arg5*/)
//
// The rdx above is not opaque: it is homed at entry [rsp+0x10] and the success path writes the
// height through it (0x1F1CB5, `grid * k + track[+0x768] + ...`), then the unit normal through r8
// (0x1F1CD4..0x1F1CE3, a cross product 0x267AE0 normalised by 0x267C00, both on its own stack).
// Nothing else in it stores anywhere but its own frame: a pure read of the track. x and z are
// world x and z, the frame `.ground` is in (MXB Coach's groundgrid.rs: row = z, untransposed).
//
// The track objects are not behind a pointer: three slots of a static array, which the bus
// accessor at 0x1BB570 indexes (`dec ecx; cmp ecx,2; ja; lea rax,[rip+disp]; imul rcx,0x6160`).
// Decoded from that lea at runtime, as for the GHS table. On a loaded track slots 1 and 2 both
// carry its grid; slot 3 was empty.
constexpr uintptr_t RVA_TRACK_SLOT_ACCESSOR = 0x1BB5B0;
constexpr uintptr_t RVA_TRACK_SLOTS         = 0x568488;  // .data, what the lea decodes to
constexpr size_t    TRACK_SLOT_STRIDE       = 0x6160;
constexpr int       TRACK_SLOT_COUNT        = 3;
constexpr size_t    TRACK_SLOT_LEA_DISP_OFF = 0x11;  // the lea's disp32
constexpr size_t    TRACK_SLOT_LEA_END_OFF  = 0x15;  // the instruction after it
constexpr size_t    OFF_TERRAIN_SIZE_X      = 0x758;
constexpr size_t    OFF_TERRAIN_SIZE_Z      = 0x75C;
constexpr size_t    OFF_TERRAIN_ORIGIN_X    = 0x764;
constexpr size_t    OFF_TERRAIN_ORIGIN_Z    = 0x76C;
// 37 bytes, the displacement wildcarded. Unique in beta21e's .text.
constexpr char SIG_TRACK_SLOT_ACCESSOR[] =
    "\x48\x83\xEC\x58\xFF\xC9\x83\xF9\x02\x77\x56\x48\x63\xC9\x48\x8D\x05\x00\x00\x00\x00"
    "\x41\xB9\x01\x00\x00\x00\x48\x69\xC9\x60\x61\x00\x00\x48\x03\xC8";
constexpr char SIG_TRACK_SLOT_ACCESSOR_MASK[] = "xxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxxxx";
// Does a function's first bytes look like somebody already detoured it? MinHook writes a
// `jmp rel32`, or `jmp [rip+disp32]` when the trampoline is out of a 2 GB jump's reach;
// other injectors use `mov rax, imm64; jmp rax`. Worth asking before the signature check
// calls a patched prologue a game update: once a hook is on, the original bytes live in
// that hook's trampoline, which is outside the module a pattern scan walks.
inline bool LooksDetoured(const uint8_t* p) {
    if (p[0] == 0xE9) return true;                                                  // jmp rel32
    if (p[0] == 0xFF && p[1] == 0x25) return true;                                  // jmp [rip+disp32]
    if (p[0] == 0x48 && p[1] == 0xB8 && p[10] == 0xFF && p[11] == 0xE0) return true; // mov rax,imm64; jmp rax
    return false;
}

// ---- hook / patch points ----
// THE row is created by the FIRST setCellText (msg 0x11B) at 0x0ABA03 - a cell-write
// auto-extends the widget, there is no separate addRow. So to hide a row we must skip
// BEFORE 0x0ABA03. The game does exactly this with its name-search filter: strstr miss
// -> jmp 0x0ACE68 at 0x0AB9D3. We mirror it by hooking the LOOP TOP (0x0AB960) and
// jmp'ing to 0x0ACE68 for spam rows, so the cells are never written = the row never
// appears. (Hooking 0x0ABAB6/hide-empty was too LATE - the row was already committed.)
constexpr uintptr_t RVA_SB_WORLD_CMD      = 0x0AA220; // string dispatch (world)
constexpr uintptr_t RVA_SB_POPULATE_LOOP  = 0x0AB920; // per-server loop TOP - our hook site
constexpr uintptr_t RVA_SB_ROW_CREATE     = 0x0AB9C3; // first setCellText (row is committed here)
constexpr uintptr_t RVA_SB_ROW_SKIP_TGT   = 0x0ACE28; // jump here to SKIP a row (row never created)
constexpr uintptr_t RVA_SB_HIDE_EMPTY_BR  = 0x0ABA76; // game's hide-empty cmp (AFTER row create; unused now)
constexpr uintptr_t RVA_SB_BUILD_CLEAR    = 0x0AB55C; // ListBegin + zero counts + ListClear

// bytes at the loop top 0x0AB960: cmp byte [rip+disp32], r12b. We verify the 3-byte
// opcode+modrm (44 38 25); the disp32 that follows is RIP-relative and build-specific,
// so it is intentionally NOT part of the check.
constexpr unsigned char SB_POPULATE_LOOP_BYTES[] = {0x44, 0x38, 0x25};
constexpr uintptr_t RVA_SB_REFRESHLIST    = 0x0AB668; // ID_REFRESHLIST branch (LAN)

// SB_Entry (working copy) field offsets. Confirmed from the populate loop disasm
// AND the runtime read-only dump ([srv.hex]):
//   entry = [rsp + rdi] (stack buffer, rdi = per-row offset). NAME is at +0x86 (the
//   dump showed the name text starting there on every row; the 2 bytes at +0x84 are
//   a binary field that only *looks* like ASCII sometimes). +0xC8 is the CAPACITY
//   (max) and +0xCC the CURRENT player count (0 => empty; the game's own hide-empty
//   cmp at 0x0ABAB6 tests +0xCC) - earlier these two were swapped. +0xDC is the
//   ping, but it is unresolved at build time (== "---" for everyone) so we don't
//   filter on it.
constexpr int SBE_STRIDE = 0x1D8, SBE_NAME = 0x86, SBE_MAXPLAYERS = 0xC8,
              SBE_PLAYERS = 0xCC, SBE_PING = 0xDC, SBE_TYPE = 0x100;
constexpr uint32_t SBE_PING_UNJOINABLE = 0xFFFFFFFFu; // ping value shown as "---"

// exact bytes at RVA_SB_HIDE_EMPTY_BR: cmp [rsp+rdi+0xCC], r12d (8 bytes). The
// filter hook verifies these before splicing, and jz's target is the skip label.
constexpr unsigned char SB_HIDE_EMPTY_BYTES[] =
    {0x44, 0x39, 0xA4, 0x3C, 0xCC, 0x00, 0x00, 0x00};

// AOB signatures (32-byte prologues; ?? = RIP/call-rel disp, wildcarded)
constexpr char SIG_SB_WORLD_CMD[] =
    "\x40\x53\x55\x56\x57\x48\x81\xEC\xF8\x05\x00\x00\x48\x8B\x05\x00\x00\x00\x00\x48\x33\xC4\x48\x89\x84\x24\xD0\x05\x00\x00\x49\x8B";
constexpr char SIG_SB_WORLD_CMD_MASK[] = "xxxxxxxxxxxxxxx????xxxxxxxxxxxxxx";

// master opcode handler (writes the server-list blob) - the clean hook target
constexpr char SIG_MP_MSG_HANDLER[] =
    "\x40\x53\x56\x57\x48\x81\xEC\x20\x07\x00\x00\x48\x8B\x05\x00\x00\x00\x00\x48\x33\xC4\x48\x89\x84\x24\x10\x07\x00";
constexpr char SIG_MP_MSG_HANDLER_MASK[] = "xxxxxxxxxxxxxx????xxxxxxxxxxx";

// ---- surgical reload: the content-load section of fcn.1400ef210 ---------------
// Transcribed verbatim from boot init, RVA 0xef68e..0xef8xx. Every content list is
// cleared and rescanned from disk (tracks, bikes, tyres, helmets, boots, riders, ...),
// but the input/sound/Steam re-init and the UI transition that follow it are skipped —
// so new mods of any type appear with no loading screen and no bounce to the menu.
//
// Boot init also carries `cmp/jge` bail-outs between some loaders (e.g. "no bikes found
// -> abort startup"). Those are deliberately NOT transcribed: they jump out of the
// routine, which is meaningless when replaying just this section.
//
// STEP MAP (beta21e, TimeDateStamp 0x6A21833D; static RE of each loader's call tree,
// 2026-10-07). Every loader lists its folder through scan_folder 0x158BE0, reached as bus
// 0x30C (then 0x30D next / 0x30E close) with the folder format and ext shown. "list" is the
// array pointer / count the row clears and rebuilds. "reads" is the only cross-row input
// found: a global another row writes, read (not written) anywhere in this row's call tree.
//   row rva     list (ptr/count)        scans "<fmt>" ext            reads
//    1 0x2460   tracks 0x109DE98/0xF43298 "%stracks" /  (0x2330, ini per entry in 0x15B0)
//               + track categories 0xF4EDB8/0xF4EE08 (0x14D0)          -
//    2 0x1CE00  tyres 0xF48618/0x109DECC  "%styres" /  (0x1CAB0)       -
//    3 0x1B790  rider cfgs 0xF3DC48/0xF3DC80 "%srider" cfg             -
//    4 0x3100   bikes 0xF4EDE8/0xF48218   "%sbikes" /  (0x2810)        -
//               + bike categories 0xF3DB40/0xF3DC88 (0x2740), and the per-bike state
//               array 0xF48210 (see RVA_BIKE_STATE): a fresh malloc, never initialised here.
//               The list is sorted by name afterwards (0x3260), so bike INDEXES reorder.
//    5 0x3FA0   series 0xF3DB38/0xF3DC98  "%sseries" /  (0x3EB0, 0x38B0)
//               reads bike categories 0xF3DB40/0xF3DC88 (0x4036..0x40C7: adds a series per
//               bike category) and tyres 0xF48618/0x109DECC (0x38B0).
//    6 0x171D0  paints\data.ini: resets the paint-date cache 0x109E080/0xF3DB48 (shared by
//               every paint row, which append to it) and sets the clear flag 0xE54D50.   -
//    7 0x17320  bike paints 0xF4EDF8/0x109DE88 "%sbikes\%s\paints" pnt, "%spaints\bikes"
//               reads the bike list 0xF4EDE8/0xF48218: entry +0 is a BIKE INDEX.
//    8 0x17950  fonts 0xF4EDA0/0xF3DB9C   "%smisc\fonts" /             -
//    9 0x17F80  helmets 0xF3DC70/0xF3DC64 "%srider\helmets" /          -
//   10 0x18360  helmet paints 0x109E090/0xF48620 "...helmets\%s\paints" pnt  helmets
//   11 0x189C0  goggles 0xF3DC28/0x10A30F4 "...helmets\%s\goggles" pnt      helmets
//   12 0x19060  helmet cams 0xF48610/0xF4EE00 "%srider\helmetcams" /   -
//   13 0x1BDD0  rider models 0xF3DC68/0xF3DC60 "%srider\riders" /      -
//   14 0x19330  suits 0xF3DC90/0xF3DB50   "...riders\%s\paints" pnt   rider models
//   15 0x1AE10  rider fonts 0xF48658/0xF3DC8C "%srider\fonts" /        -
//   16 0x1B420  animations 0xF3E220/0x109DE8C "%srider\animations" /   -
//   17 0x19DA0  boots 0xF4EDB0/0xF3DB58   "%srider\boots" /            -
//   18 0x1A110  boot paints 0xF432A0/0xF48660 "...boots\%s\paints" pnt  boots
//   19 0x1A770  gloves 0xF48208/0xF3DC58  "...riders\%s\gloves" pnt   rider models
//   20 0x1C140  protections 0xF432A8/0x106BB28 "%srider\protections" /  -
//   21 0x1C450  protection paints 0xF4EDD0/0xF432C0 "...protections\%s\paints" pnt  protections
// Nothing among the rows reads the track globals, so tracks stand alone. The bike list
// feeds rows 5 and 7 (series by category name, bike paints by index). Outside the table,
// the bike chooser (0x91570) keeps its filtered view INSIDE the state array (+4 slots,
// filled by 0x8EF20) with its own count 0x4C2F18; see RVA_BIKE_CHOOSER_N.
constexpr RLStep kReloadSteps[] = {
    {0,0,0,0,0x2460,"tracks"}, {0,0,0,0,0x1CCD0,"tyres"},
    {1,0xF3DC80,0x109DEC4,0xF3DC48,0x1B660,"rider cfgs"},
    {0,0,0,0,0x3100,"bikes"}, {0,0,0,0,0x3FA0,"series"}, {0,0,0,0,0x170A0,"paints data.ini"},
    {1,0x109DE88,0xF3DC40,0xF4EDF8,0x171F0,"bike paints"},
    {1,0xF3DB9C,0xF3DC9C,0xF4EDA0,0x17820,"fonts"},
    {0,0,0,0,0x17E50,"helmets"},
    {1,0xF48620,0xF3DB64,0x109E090,0x18230,"helmet paints"},
    {1,0x10A30F4,0xF4EDDC,0xF3DC28,0x18890,"goggles"},
    {1,0xF4EE00,0x109DE90,0xF48610,0x18F30,"helmet cams"},
    {0,0,0,0,0x1BCA0,"rider models"},
    {1,0xF3DB50,0x109DEA8,0xF3DC90,0x19200,"suits"},
    {1,0x109DEA4,0xF3DC8C,0xF48658,0x1ACE0,"rider fonts"},
    {0,0,0,0,0x1B2F0,"animations"}, {0,0,0,0,0x19C70,"boots"},
    {1,0xF48660,0xF4EDE0,0xF432A0,0x19FE0,"boot paints"},
    {1,0xF3DC58,0xF432B4,0xF48208,0x1A640,"gloves"},
    {1,0x106BB28,0x109DEB0,0xF432A8,0x1C010,"protections"},
    {1,0xF432C0,0xF48608,0xF4EDD0,0x1C320,"protection paints"},
};
constexpr int kReloadStepCount = (int)(sizeof(kReloadSteps) / sizeof(kReloadSteps[0]));

// The two operands the DIR steps pass. `RELOAD_STR` is the empty string the game hands
// its loaders for "the game dir" (cwd); `RELOAD_MODS` is the mods-folder path global,
// scanned only when non-empty — exactly the `cmp byte ptr [mods], 0 / je` the game does.
constexpr uintptr_t RVA_RELOAD_STR  = 0x33592C;   // the NUL after "mods" (rederive derives it)
constexpr uintptr_t RVA_RELOAD_MODS = 0xE54B44;

// ---- live paints (add-only) -------------------------------------------------
// The game picks a rider's paint ONCE, when it builds their bike: paint_apply looks the
// name up in the scanned paints table and hands the .pnt path to the engine, which bakes
// it into that bike's materials. A name that is not in the table gives "" = stock. So a
// paint that arrives after the bike was built stays stock until something re-applies it.
// That is what RefreshPaints does, after the paints row (0x17320) of the reload has run.
// Removing a paint is NOT covered: paint_apply with "" is a no-op, not a revert.
constexpr uintptr_t RVA_PAINTS_LOADER = 0x171F0;   // the DIR row in kReloadSteps
// Every paint list's loader - bike, suit, gloves, boots, helmet, goggles - each a DIR row of
// kReloadSteps. A paint-only refresh replays just these rows (RequestPaintRefresh).
constexpr uintptr_t kPaintReloadRvas[] = {0x171F0, 0x19200, 0x1A640, 0x19FE0, 0x18230, 0x18890};
// Rider gear: helmets (+ paints, goggles), helmet cams, rider models (+ suits, gloves),
// boots (+ paints), protections (+ paints), and the bike paints (same pass). Model lists
// are SC rows that come before the paint rows indexing into them in the table.
constexpr uintptr_t kGearReloadRvas[] = {0x17E50, 0x18230, 0x18890, 0x18F30, 0x1BCA0, 0x19200,
                                         0x19C70, 0x19FE0, 0x1A640, 0x1C010, 0x1C320, 0x171F0};
// Tracks only: nothing else in the table reads the track list (STEP MAP above).
constexpr uintptr_t kTrackReloadRvas[] = {0x2460};
// Bikes and what is derived from them: the bike list, the series (one per bike category),
// and the bike paints, whose entries hold bike indexes the re-sorted list invalidates.
// Tyres stay: series reads them, but a bikes refresh leaves them as they are.
constexpr uintptr_t kBikeReloadRvas[] = {0x3100, 0x3FA0, 0x171F0};
constexpr uintptr_t RVA_BIKES_LOADER = 0x3100;
// Per-bike state, 8 bytes per bike: +0 u8 "available" (memset 0 then set 1 by the caching
// pass, 0x634BB / 0x63C5B; cleared on a failed load, 0x69EEF), +4 i32 slot (= own index
// after caching, 0x69EC7; the chooser's filtered list, written by 0x8EF20). Bike load
// 0x3100 replaces the pointer with an uninitialised malloc and does not free the old one.
constexpr uintptr_t RVA_BIKE_STATE   = 0xF48210;
constexpr int       BIKE_STATE_STRIDE = 8;
// The bike chooser's filtered count. 0x91570's ID_CURBIKE branch (0x92538..0x925BB) walks
// [0, this) of the state slots as bike indexes and _stricmps each bike's name - the
// 0x9259F crash. Only 0x8EF20 rebuilds it (from 0x91706 / 0x9232E); 0 is an empty chooser.
constexpr uintptr_t RVA_BIKE_CHOOSER_N = 0x4C2F18;
constexpr uintptr_t RVA_PAINT_APPLY   = 0x4DB40;   // (int bike_idx, char* name, int* handle)
// Per-rider visual bike model sync (beta21e). These builders take a rider-gfx block at
// vehicle+0x274. 0x4D8C0's callers are 0x5D930 (vehicle create), 0x5F386 (rider re-load
// 0x5E570), and 0x6F1CC; the last passes some other block and must pass through unchanged.
constexpr uintptr_t RVA_BIKE_BUILD = 0x4D7B0; // (void* gfxBlock, int bikeIdx, ...), 19 args
constexpr uintptr_t RVA_BIKE_BUILD_DEFERRED = 0x44F10; // (void* block, int bikeIdx, ...), 21 args
constexpr uintptr_t RVA_BIKE_PAINT_LOOKUP = 0x454B0; // stand clone: (block, bikeIdx, paint, out)
// beta21e 0x4CA20: memset the block, then 0x4A700 clones the bike objects from bikeIdx's
// templates. The mesh comes from here, not from 0x4D7B0 (which only paints).
constexpr uintptr_t RVA_BIKE_TEMPLATE_COPY = 0x4C910; // (void* gfxBlock, int bikeIdx, int tyre, ...)
constexpr uintptr_t RVA_BIKE_GFX_LOAD = 0x48060; // int(bikeIdx, mode), skipped if entry+0x5D0 != 0
constexpr int       BIKE_GFX_STATE = 0x5D0; // int in bike entry: 0 = gfx not loaded
constexpr int       BIKE_COCKPIT_STATE = 0xF70; // same, for its cockpit (the loader's second half)
// The main menu's bike: one gfx block of its own, outside the vehicle records. Its page (21e 0xE8790,
// ID_PLACEHOLDER) frees and rebuilds it through the deferred builder on every bike or paint pick.
constexpr uintptr_t RVA_MENU_GFX = 0x4CACC0;
// vfs_open(int* handle, const char* path): the loose file, else the folder's .pkz. At the two offsets it calls
// the jumps to the CRT's fopen and fclose, the only ones any reader uses.
constexpr uintptr_t RVA_VFS_OPEN = RVA_VFS_LOOKUP;
constexpr int VFS_OPEN_FOPEN = 0x1D4, VFS_OPEN_FCLOSE = 0x37A;
constexpr uintptr_t RVA_PAINT_TABLE   = 0xF4EDF8;  // qword: pointer to the paints table
constexpr uintptr_t RVA_PAINT_COUNT   = 0x109DE88; // int32 paints count
constexpr int       PAINT_STRIDE      = 0x18C;     // +0x00 bike index, +0x04 name
constexpr int       PAINT_BIKE        = 0x00;
constexpr int       PAINT_NAME        = 0x04;
constexpr int       PAINT_LABEL       = 0x24, PAINT_LABEL_LEN = 100;   // what the paint picker shows
constexpr uintptr_t RVA_PAINT_CAP     = 0xF3DC40;  // int32 rows allocated; the loader doubles it
// Vehicle records: one per remote rider, filled by vehicle create 0x5CAE0.
constexpr uintptr_t RVA_VEHICLES      = 0xF4EE20;
constexpr int       VEHICLE_MAX       = 50;
constexpr int       VEHICLE_STRIDE    = 0x5B24;    // +0x00 live
// Vehicle-record fields session end's per-vehicle teardown (0x71D50) touches; the bike-change
// cleanup runs that teardown on the old own-vehicle record. Map: game/rider_gfx.c.
constexpr uintptr_t RVA_VEHICLE_GFX_FREE = 0x4DFC0;   // int(void* rec+0x274): every gfx object
constexpr uintptr_t RVA_VEHICLE_SUBFREE  = 0x4FD60;   // void(void* rec+0x4EEC)
constexpr uintptr_t RVA_BIKE_PAINTS_ARG  = 0x109DE94; // the int bus 0xCF takes first
constexpr uintptr_t RVA_LOAD_REQUESTS    = 0xE5A6A0;  // 100 x 0x40: +0 live, +4 conn id, +0x30 vehicle+1
constexpr int       LOAD_REQUEST_MAX     = 100;
constexpr int       LOAD_REQUEST_STRIDE  = 0x40;
// The riders in the session: 50 slots filled by CLIENTS_LIST (0x2A5394), +0 state (0 = free), +4 the conn id a load
// request names, +0x14 the 684-byte block the rider's own client built (0x5FF60): name, bike, gear and at +0x288 its GUID,
// 9 bytes, low byte first (FF + SteamID64). The server relays the block as it came.
constexpr uintptr_t RVA_ROSTER           = 0x599044;
constexpr int       ROSTER_MAX = 50, ROSTER_STRIDE = 0x2E0, ROSTER_ID = 0x04, ROSTER_NAME = 0x14, ROSTER_GUID = 0x29C;
// A replay's riders (copied out by 0x117D60): +0 live, +4 name, +0x24 bike, +0x264 race number. No GUID in there.
constexpr uintptr_t RVA_REPLAY_RIDERS    = 0xE4BA88;
constexpr int       REPLAY_RIDER_MAX = 50, REPLAY_RIDER_STRIDE = 0x2A0, REPLAY_RIDER_NAME = 0x04;
constexpr int       VEH_REPLAY_SLOT  = 0x5B18;     // a replay vehicle's row in RVA_REPLAY_RIDERS, set before it is built
constexpr int VEH_KEY = 0x0C, VEH_ID = 0x04, VEH_KIND = 0x270, VEH_50A8 = 0x50A8, VEH_LIVE2 = 0x50AC,
              VEH_ENTITY_ON = 0x50B0, VEH_ENTITY = 0x50B8, VEH_50BC = 0x50BC, VEH_SUB = 0x4EEC,
              VEH_5838 = 0x5838, VEH_TEAM = 0x5B20;
constexpr int       VEH_BIKE          = 0x30;      // bike folder name (roster blob +0x20)
constexpr int       VEH_PAINT         = 0x90;      // paint name
constexpr int       VEH_HANDLE        = 0x5B0C;    // int handle: the cloned "stand" bike (0x4CD60)
// The bike that is actually ridden and drawn is a set of engine objects in the rider-gfx
// block at +0x274, built by 0x4D8C0 -> 0x4CE00. That builder paints each of these handles
// with the same .pnt path (bus 0x9E at 0x4CEE1, 0x4CF55 x2, 0x4CF7A/0x4CF86/0x4CF97).
constexpr int       VEH_GFX           = 0x274;
// Rider/bike gfx builder: 21 args; rider model a6, helmet a7, boots a13.
constexpr uintptr_t RVA_RIDER_GFX_BUILD = 0x4CCF0;
constexpr int       VEH_GFX_PAINTED[] = { 0x00, 0x10, 0x14, 0x50, 0x60, 0x70 };

// Rider gear. The same builder (0x4CE00) paints three more objects of the rider-gfx block,
// each with a '|'-joined list of .pnt paths, one per paint source, looked up by name in
// that source's scanned table (entry +0 = the model's index, +4 name, +0x88 root dir) and
// formatted as fmt(root, model folder, name). Every table here is a DIR row of the reload.
//   suit + gloves   -> +0x1D4          (0x4D173..0x4D3A3)
//   boots paint     -> +0x1D8, +0x1DC  (0x4D3A9..0x4D4DD)
//   helmet + goggles-> +0x1E0          (0x4D4DF..0x4D7AD)
// A part is only painted when its MODEL is installed; a missing model is a different
// object entirely and is not something a repaint can fix.
struct GearSrc  { uintptr_t table, count; const char* fmt; int veh_name; };
struct GearPart {
    const char* what;
    uintptr_t model_table, model_count; int model_stride; int veh_model;
    GearSrc src[2]; int nsrc;
    int handle[2]; int nhandle;
};
constexpr GearPart kGearParts[] = {
    {"suit", 0xF3DC68, 0xF3DC60, 0x1224, 0x0D0,
     {{0xF3DC90, 0xF3DB50, "%srider\\riders\\%s\\paints\\%s.pnt", 0x170},
      {0xF48208, 0xF3DC58, "%srider\\riders\\%s\\gloves\\%s.pnt", 0x1F0}}, 2,
     {0x1D4, 0}, 1},
    {"boots", 0xF4EDB0, 0xF3DB58, 0x208, 0x1B0,
     {{0xF432A0, 0xF48660, "%srider\\boots\\%s\\paints\\%s.pnt", 0x1D0}, {}}, 1,
     {0x1D8, 0x1DC}, 2},
    {"helmet", 0xF3DC70, 0xF3DC64, 0x268, 0x0F0,
     {{0x109E090, 0xF48620, "%srider\\helmets\\%s\\paints\\%s.pnt", 0x110},
      {0xF3DC28, 0x10A30F4, "%srider\\helmets\\%s\\goggles\\%s.pnt", 0x130}}, 2,
     {0x1E0, 0}, 1},
};
constexpr int kGearPartCount = (int)(sizeof(kGearParts) / sizeof(kGearParts[0]));
constexpr uint32_t CMD_APPLY_PAINT = 0x9E;   // bus(0x9E, int handle, const char* paths)

// ---- rider rebuild (EXPERIMENTAL) --------------------------------------------
// Tear one remote rider down the way session end does (0x71D50, per vehicle) and build
// them again with vehicle create, so models and paints are all looked up afresh.
constexpr uintptr_t RVA_VEHICLE_CREATE = 0x5CA30;  // int(int conn_id, int flag)
constexpr uintptr_t RVA_RIDER_RELOAD   = 0x5E520;  // int(int conn_id): the CHANGEINFO rebuild
// Rider parts of the rider-gfx block, as the game's teardown 0x44950 drops them.
constexpr uintptr_t RVA_ATTACH_DROP  = 0x37B50;   // void(int a, int b): drop attachment (a, b)
constexpr int GFX_BUILT              = 0x1D0;     // rider objects built -> builder only repaints
constexpr int GFX_RIDER_ATTACH_A     = 0x374;     // attachments of the rider body (+0x1D4)
constexpr int GFX_RIDER_ATTACH_B     = 0x378;
constexpr int GFX_RIDER_PARTS[]      = {0x1D4, 0x1D8, 0x1DC, 0x1E0, 0x1E4, 0x1F4, 0x1F8};
// The game's notice ring ("X joined", "X disconnected"): 100 lines of 0x108, text at +0x64.
// 0x5E570 appends a CC_Joined line at 0x5FD4A..0x5FE53; the rebuild puts the ring back.
constexpr uintptr_t RVA_NOTICES      = 0xE5BFA0;
constexpr int       NOTICE_MAX       = 100;
constexpr int       NOTICE_STRIDE    = 0x108;
constexpr uintptr_t RVA_NOTICE_COUNT = 0xE626D4;   // lines used, up to NOTICE_MAX
constexpr uintptr_t RVA_NOTICE_WRAP  = 0xE627D8;   // next slot once the ring is full
constexpr uintptr_t RVA_NOTICE_SEQ   = 0xE627DC;   // running sequence number

// ---- mid-session change (F8 -> 0) - map: net/change.c ---------------------------------------
constexpr uint32_t  CMD_CHANGE_REQUEST = 0x366;    // bus(0x365, blob*, len) -> CHANGEREQUEST 0x0F
constexpr uintptr_t RVA_NET_EVENT_PTR  = 0x9CB8B0; // client net-event callback (0x120890)
constexpr int       NET_EVENT_CHANGEANSWER = 4;    // raised by CHANGEANSWER with the rej code
constexpr uintptr_t RVA_IDENTITY_LEN   = 0x598D74; // i32: the identity the server last accepted
constexpr uintptr_t RVA_IDENTITY       = 0x598D78; // its bytes (0x2AC when a client builds it)
constexpr int       IDENTITY_MIN       = 0x288;    // mxbserver refuses anything shorter than 648
constexpr int       IDENTITY_MAX       = 0x2CB;    // the server's read cap
constexpr uintptr_t RVA_SELECTION      = 0xE54A40; // local selection; blob fields copy from here
constexpr uintptr_t RVA_OWN_VEHICLE    = 0xE62710; // i32: own vehicle record + 1 (0 = none); a change moves it (0x6ABB0)
constexpr uintptr_t RVA_CHANGE_BUSY    = 0xE6270C; // i32: 0x5E570 builds at once while non-zero (0x6ABB0 and mode 35 zero it)
constexpr int       VEH_RIDING         = 0x50C4;   // on the LOCAL vehicle: riding; 0x5E570 defers rider builds while set
// The UI page stack - which screen the player is on. Map: ui/pages.c.
constexpr uintptr_t RVA_PAGE_TABLE     = 0x3954F0; // 34 x 0x28: +0 name*, +8 enter, +0x10, +0x18
constexpr int       PAGE_STRIDE        = 0x28;
constexpr int       PAGE_COUNT         = 34;
constexpr uintptr_t RVA_PAGE_LAYER     = 0x4CF9A8; // i32: current layer, 1-based
constexpr uintptr_t RVA_PAGE_STACKS    = 0xE55CA4; // per layer, stride 0x254: +0 depth, +4 i32 page[4] (1-based)
constexpr int       PAGE_STACK_STRIDE  = 0x254;
constexpr int       PAGE_STACK_MAX     = 4;
// The Esc menu over the track. Online it is not a page (the stack stays {mtrackm}) and the
// simulation keeps running behind it, so these are what tell it apart from riding. Found on
// beta21f by diffing the writable sections across three Esc toggles on a hidden rig
// (2026-11-24); both flipped every time and nothing else did as cleanly.
constexpr uintptr_t RVA_UI_DEPTH       = 0x57AE88; // i32: 1 riding, 2 with the Esc menu up
constexpr uintptr_t RVA_GAME_INPUT     = 0x57A81C; // u8: 1 riding, 0 with the Esc menu up
constexpr int       SEL_FIRST          = 0xAE0;    // bike folder - first field the panel writes
constexpr int       SEL_SPAN           = 0xCE0 - 0xAE0 + 0x20;   // through the last gear field
constexpr uintptr_t RVA_RIDER_LINK     = 0x629A0;  // GAME_MESSAGE kind 15: int(int[2]{race_num, slot})
constexpr uintptr_t RVA_RACE_ENTRY_COUNT = 0x5121D8;
constexpr uintptr_t RVA_RACE_ENTRY_KEY   = 0x5122A4; // first entry's race number; slot at +0xC
constexpr int       RACE_ENTRY_STRIDE    = 0x178;
constexpr int VEH_LINK = 0x5B18;   // the index kind 15 links (other VEH_* in the teardown block)

// ---- the rider's animated skeleton (MXB Coach RIDER_BONES) --------------------------------
// How this was found: docs/RIDER_BONES.md. Read-only: nothing here is written or called.
//
// Every rider is a set of engine objects (rider-gfx block above). The rider BODY object
// (gfx +0x1D4) is a skinned model: it owns a node hierarchy loaded from the rider model, and
// the animations in rider\animations\<type>\*.anm are bound to those nodes by name. Each frame
// the engine blends the animations into every node's local matrix, applies the head turn on
// top, and multiplies down the tree into each node's world matrix [confirmed statically]. The
// mesh is skinned from those [inferred: the draw path was not traced]. They are what
// RIDER_BONES records. NOT YET CONFIRMED AGAINST A RUNNING GAME.
//
//   own vehicle   [RVA_OWN_VEHICLE] - 1, a record of RVA_VEHICLES (VEHICLE_STRIDE each)
//   gfx block     record + VEH_GFX
//     +0x000      i32 bike body handle; placed at chassis x T(+0x004) every frame
//     +0x004      f32[3] the bike body's offset from the physics chassis
//     +0x1D4      i32 rider body handle; placed from the rider body transform (sim +0x438)
//   handle -> object:  [RVA_OBJ_TABLE]: i32 count, then {i32 handle, pad, object*} x count,
//                      sorted by handle (binary search, 0x15C270)
//   object
//     +0x11C      f32[16] world matrix, row-major, column vectors (translation at [3],[7],[11])
//     +0x1E8      i32 which hierarchy; the animated update forces 0
//     +0x1F0      hierarchy*[]  (the animated one is [0])
//   hierarchy
//     +0x04 / +0x08   root count / i32 root node indices
//     +0x10 / +0x18   node count / node array, NODE_STRIDE each, indexed from 0
//   node
//     +0x000      char name[0x64] ("riderRIG_Head", ...), NUL-terminated
//     +0x064      u32 flags (bit 8: head-turn override on top of the animation)
//     +0x068      f32[16] local from the animation blend
//     +0x0C0      f32[16] local actually used (after the override)
//     +0x100      f32[16] world = parent world x local (the root's parent: object +0x11C)
//     +0x290      i32 child count     +0x298  i32* child node indices
//
// Version check: the exe's TimeDateStamp must be beta21e's, AND every site below must match
// byte for byte in the running process (call targets wildcarded). Each one pins a field this
// reads; any mismatch and RIDER_BONES reports "unknown build" and reads nothing.
constexpr uint32_t  RB_BUILD_STAMP    = 0x6A21833D;   // beta21e
constexpr uintptr_t RVA_OBJ_TABLE     = 0x584870;     // qword: the object handle table
constexpr int       OBJ_TABLE_ENTRIES = 0x04;         // first entry
constexpr int       OBJ_TABLE_STRIDE  = 0x10;
constexpr int       OBJ_TABLE_PTR     = 0x08;         // object* within an entry
constexpr int       OBJ_WORLD         = 0x11C;
constexpr int       OBJ_HIERS         = 0x1F0;
constexpr int       HIER_ROOT_COUNT   = 0x04;
constexpr int       HIER_ROOTS        = 0x08;
constexpr int       HIER_NODE_COUNT   = 0x10;
constexpr int       HIER_NODES        = 0x18;
constexpr int       NODE_STRIDE       = 0x3F8;
constexpr int       NODE_NAME         = 0x000;
constexpr int       NODE_NAME_LEN     = 0x64;
constexpr int       NODE_WORLD        = 0x100;
constexpr int       NODE_CHILD_COUNT  = 0x290;
constexpr int       NODE_CHILDREN     = 0x298;
constexpr int       GFX_BIKE_BODY     = 0x000;
constexpr int       GFX_BIKE_OFFSET   = 0x004;
constexpr int       GFX_RIDER_BODY    = 0x1D4;

// node world = parent world x local: hier +0x18, stride 0x3F8, local +0xC0, world +0x100,
//   children +0x290 / +0x298 (0x2430F0, recursive)
constexpr uintptr_t RVA_RB_NODE_WORLD = 0x2430F0;
constexpr char SIG_RB_NODE_WORLD[] =
    "\x48\x89\x5C\x24\x10\x4C\x89\x44\x24\x18\x48\x89\x4C\x24\x08\x55\x56\x57\x48\x81\xEC\xA0"
    "\x00\x00\x00\x48\x8B\x79\x18\x48\x63\xEA\x48\x8B\xF1\x48\x8B\xDD\x48\x69\xDB\xF8\x03\x00"
    "\x00\x48\x8D\x54\x3B\x68\x48\x8D\x8C\x3B\xC0\x00\x00\x00\xE8\x00\x00\x00\x00\x0F\xBA\x64"
    "\x3B\x64\x08\x73\x0A\x8B\xD5\x48\x8B\xCE\xE8\x00\x00\x00\x00\x48\x8B\x94\x24\xD0\x00\x00"
    "\x00\x48\x8D\xB4\x3B\x00\x01\x00\x00\x4C\x8D\x84\x3B\xC0\x00\x00\x00\x48\x8B\xCE\xE8\x00"
    "\x00\x00\x00\x0F\xBA\x64\x3B\x64\x0E\x73\x39\x48\x8D\x94\x3B\x44\x02\x00\x00\x48\x8D\x4C"
    "\x24\x20\xE8\x00\x00\x00\x00\x48\x8D\x54\x24\x20\x48\x8D\x4C\x24\x60\x4C\x8B\xC6\xE8\x00"
    "\x00\x00\x00\x48\x8D\x94\x3B\x04\x02\x00\x00\x4C\x8D\x44\x24\x60\x48\x8B\xCE\xE8\x00\x00"
    "\x00\x00\x0F\xBA\x64\x3B\x64\x0B\x73\x18\x4C\x8D\x84\x3B\x80\x01\x00\x00\x48\x8D\x8C\x3B"
    "\xC0\x01\x00\x00\x48\x8B\xD6\xE8\x00\x00\x00\x00\x33\xF6\x39\xB4\x3B\x90\x02\x00\x00\x7E"
    "\x32\x48\x8B\xEE\x48\x8B\x84\x3B\x98\x02\x00\x00\x48\x8B\x8C\x24\xC0\x00\x00\x00\x4C\x8D"
    "\x84\x3B\x00\x01\x00\x00\x8B\x14\x28\xE8\x00\x00\x00\x00\xFF\xC6\x48\x83\xC5\x04\x3B\xB4"
    "\x3B\x90\x02\x00\x00\x7C\xD1";
constexpr char SIG_RB_NODE_WORLD_MASK[] =
    "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxx????xxxxxxx"
    "xxxxxxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxx????xxxxxxxxxxxxxxxxx??"
    "??xxxxxxxxxxxxxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx????xxxxxxxx"
    "xxxxxxx";
// per-frame animated-object update: obj +0x1E8 = 0, blend (0x21FDD0), world (0x243220),
//   then hier = obj +0x1F0[+0x1E8], node count hier +0x10
constexpr uintptr_t RVA_RB_ANIM_UPDATE = 0x221BB4;
constexpr char SIG_RB_ANIM_UPDATE[] =
    "\x44\x89\xA1\xE8\x01\x00\x00\xE8\x00\x00\x00\x00\x48\x8B\xCF\xE8\x00\x00\x00\x00\x48\x8B"
    "\xCF\xE8\x00\x00\x00\x00\x4C\x63\x9F\xE8\x01\x00\x00\x45\x8B\xC4\x4A\x8B\x94\xDF\xF0\x01"
    "\x00\x00\x81\xA7\x10\x01\x00\x00\xFF\xEF\xFF\xFF\x44\x39\x62\x10";
constexpr char SIG_RB_ANIM_UPDATE_MASK[] =
    "xxxxxxxx????xxxx????xxxx????xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
// bus 0x5A: 64 bytes into obj +0x11C (the object's world matrix)
constexpr uintptr_t RVA_RB_OBJ_SETMATRIX = 0x2197B7;
constexpr char SIG_RB_OBJ_SETMATRIX[] =
    "\x48\x8D\x88\x1C\x01\x00\x00\x48\x8B\xD3\x41\xB8\x40\x00\x00\x00";
constexpr char SIG_RB_OBJ_SETMATRIX_MASK[] =
    "xxxxxxxxxxxxxxxx";
// handle -> object: binary search, entries at table +4, 16 bytes: i32 handle, object* at +8
constexpr uintptr_t RVA_RB_HANDLE_LOOKUP = 0x15C270;
constexpr char SIG_RB_HANDLE_LOOKUP[] =
    "\x89\x54\x24\x10\x48\x89\x4C\x24\x08\x48\x83\xEC\x38\x83\x7C\x24\x48\x00\x75\x07\x33\xC0"
    "\xE9\xB1\x00\x00\x00\x48\x83\x7C\x24\x40\x00\x75\x07\x33\xC0\xE9\xA2\x00\x00\x00\x48\x8B"
    "\x44\x24\x40\x48\x89\x44\x24\x10\x48\x8B\x44\x24\x40\x48\x89\x44\x24\x20\x48\x8B\x44\x24"
    "\x20\x48\x83\xC0\x04\x48\x89\x44\x24\x20\xC7\x44\x24\x08\x00\x00\x00\x00\x48\x8B\x44\x24"
    "\x10\x8B\x00\x89\x44\x24\x28\x8B\x4C\x24\x28\x8B\x44\x24\x08\x03\xC1\x99\x2B\xC2\xD1\xF8"
    "\x89\x44\x24\x18\x48\x63\x4C\x24\x18\x48\x6B\xC9\x10\x48\x8B\x44\x24\x20\x48\x03\xC1\x48"
    "\x89\x04\x24\x48\x8B\x0C\x24\x8B\x44\x24\x48\x39\x01\x75\x0C\x48\x8B\x04\x24\x48\x8B\x40"
    "\x08";
constexpr char SIG_RB_HANDLE_LOOKUP_MASK[] =
    "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx"
    "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";
// mov rcx, [rip -> 0x584870]: the object handle table
constexpr uintptr_t RVA_RB_OBJ_TABLE = 0x21D21B;
constexpr char SIG_RB_OBJ_TABLE[] =
    "\x48\x8B\x0D\x4E\x76\x36\x00";
constexpr char SIG_RB_OBJ_TABLE_MASK[] =
    "xxxxxxx";
// anim load matches each track to a node by the name at node +0x00
constexpr uintptr_t RVA_RB_NODE_NAME = 0x21CFD3;
constexpr char SIG_RB_NODE_NAME[] =
    "\x48\x8B\x83\xF0\x01\x00\x00\x48\x8B\x48\x18\x48\x03\xCD\xE8\x00\x00\x00\x00";
constexpr char SIG_RB_NODE_NAME_MASK[] =
    "xxxxxxxxxxxxxxx????";
// pose code: rider body (gfx +0x1D4) placed from sim +0x438 with bus 0x5A
constexpr uintptr_t RVA_RB_BODY_PLACE = 0x54446;
constexpr char SIG_RB_BODY_PLACE[] =
    "\x48\x8D\x96\x38\x04\x00\x00\x48\x8D\x8C\x24\xD0\x00\x00\x00\xE8\x00\x00\x00\x00\x8B\x97"
    "\xD4\x01\x00\x00\x4C\x8D\x84\x24\xD0\x00\x00\x00\xB9\x5A\x00\x00\x00\xFF\x15\xD5\x27\x51"
    "\x00";
constexpr char SIG_RB_BODY_PLACE_MASK[] =
    "xxxxxxxxxxxxxxxx????xxxxxxxxxxxxxxxxxxxxxxxxx";
// pose code: bike body (gfx +0x00) placed from sim +0x04 x T(gfx +0x04) with bus 0x5A
constexpr uintptr_t RVA_RB_BIKE_PLACE = 0x52458;
constexpr char SIG_RB_BIKE_PLACE[] =
    "\xF3\x0F\x10\x5F\x0C\xF3\x0F\x10\x57\x08\x48\x8D\x8C\x24\xD0\x00\x00\x00\xF3\x0F\x10\x4F"
    "\x04\xE8\x00\x00\x00\x00\x48\x8D\x46\x04\x4C\x8D\x84\x24\xD0\x00\x00\x00\x48\x8D\x8C\x24"
    "\xD0\x00\x00\x00\x48\x8B\xD0\x48\x89\x84\x24\x10\x01\x00\x00\xE8\x00\x00\x00\x00\x8B\x17"
    "\x4C\x8D\x84\x24\xD0\x00\x00\x00\xB9\x5A\x00\x00\x00\xFF\x15\x9B\x47\x51\x00";
constexpr char SIG_RB_BIKE_PLACE_MASK[] =
    "xxxxxxxxxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx????xxxxxxxxxxxxxxxxxxxxx";
// own vehicle [0xE62710]-1, x 0x5B24 + 0xF4EE20, gfx at +0x274
constexpr uintptr_t RVA_RB_OWN_GFX = 0xA7282;
constexpr char SIG_RB_OWN_GFX[] =
    "\x44\x8B\x1D\x87\xB4\xDB\x00\x48\x8D\x05\x90\x7B\xEA\x00\x41\xFF\xCB\x33\xF6\x4D\x63\xE3"
    "\x4D\x69\xE4\x24\x5B\x00\x00\x4C\x03\xE0\x39\xB4\x24\xE8\x06\x00\x00\x74\x2F\x48\x8D\x94"
    "\x24\xE0\x00\x00\x00\x49\x8D\x8C\x24\x74\x02\x00\x00\x45\x33\xC9\x45\x33\xC0";
constexpr char SIG_RB_OWN_GFX_MASK[] =
    "xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx";

struct CodeSig { uintptr_t rva; const char* bytes; const char* mask; const char* what; };
constexpr CodeSig kRiderBoneSigs[] = {
    {RVA_RB_NODE_WORLD, SIG_RB_NODE_WORLD, SIG_RB_NODE_WORLD_MASK, "node world"},
    {RVA_RB_ANIM_UPDATE, SIG_RB_ANIM_UPDATE, SIG_RB_ANIM_UPDATE_MASK, "anim update"},
    {RVA_RB_OBJ_SETMATRIX, SIG_RB_OBJ_SETMATRIX, SIG_RB_OBJ_SETMATRIX_MASK, "obj setmatrix"},
    {RVA_RB_HANDLE_LOOKUP, SIG_RB_HANDLE_LOOKUP, SIG_RB_HANDLE_LOOKUP_MASK, "handle lookup"},
    {RVA_RB_OBJ_TABLE, SIG_RB_OBJ_TABLE, SIG_RB_OBJ_TABLE_MASK, "obj table"},
    {RVA_RB_NODE_NAME, SIG_RB_NODE_NAME, SIG_RB_NODE_NAME_MASK, "node name"},
    {RVA_RB_BODY_PLACE, SIG_RB_BODY_PLACE, SIG_RB_BODY_PLACE_MASK, "body place"},
    {RVA_RB_BIKE_PLACE, SIG_RB_BIKE_PLACE, SIG_RB_BIKE_PLACE_MASK, "bike place"},
    {RVA_RB_OWN_GFX, SIG_RB_OWN_GFX, SIG_RB_OWN_GFX_MASK, "own gfx"},
};
constexpr int kRiderBoneSigCount = (int)(sizeof(kRiderBoneSigs) / sizeof(kRiderBoneSigs[0]));

} // namespace mxb

// ============ GP Bikes ========================================================
// Same engine, same source, different build — so the analogous routines exist but every
// RVA differs. Recovered statically from an unpacked `gpbikes.exe` (SteamStub removed with
// Steamless; ImageBase 0x140000000, `.text` entropy 6.035).
//
// Only what live mod reload needs is here. The server browser / master protocol group and
// the in-game bike array are NOT ported — see `offsets_complete` on GameOffsets below,
// which keeps those features off rather than letting them fire at MX Bikes addresses.
//
// UNVERIFIED AT RUNTIME: every constant below was derived by static analysis and has not
// been confirmed under a debugger. See tasks/gp-bikes-port.md for the full derivation.
//
// THE TABLE TOOK THE GAME DOWN IN THE FIELD (2026-08-09). A reporter's v0.11.0 log shows
// the reload killing GP Bikes: `[reload] surgical content reload` with no `[reload] done`
// after it, and the process gone — once on the first reload of a session, and once on the
// fourth after three clean ones. So `reload_verified` below is false and the reload is
// REFUSED on GP Bikes unless explicitly armed (`--unsafe-reload`). It is a table to
// finish deriving, not a feature that works.
//
// What that log DOES settle (it is not all bad news — see the per-step notes):
//   * The SC assumption is right for the categories it reaches. Boot scans stack as
//     `<scanner> <- <inside loader> <- <boot-init return> <- 0x402e5(WinMain)`, and for
//     tracks/tyres/rider/bikes the game-dir and mods-dir scans share ONE boot-init return
//     with two call sites inside the loader — the loader does both directories itself.
//   * Boot content load runs on the WinMain thread. Our replay runs on whichever thread
//     calls SwapBuffers; if those differ, replaying these loaders races the game's own
//     use of the lists, which fits an intermittent kill exactly. Both threads now log
//     their id ([capture] scan tid=, [reload] ... tid=) so the next log settles it.
//   * The log reaches only 5 of the 13 categories — `LogScanCallers` stops after 16
//     stack shots — so the other 8 RVAs remain string-derived guesses. Any one of them
//     landing on the wrong function would corrupt the heap much like this.
namespace gpb {

// Boot content-load + app-init; GP twin of mxb::RVA_CONTENT_INIT.
//   Identified by fingerprinting MX's routine by the strings it references (%sglobal.ini,
//   mods, cache, %stextures\, lastprofile, %sprofiles\%s\profile.ini, texture_quality,
//   core, ...) with `mxbikes.ini` swapped for `gpbikes.ini`: this function shares 19 of
//   those 23, is one of only three referencing "gpbikes.ini", is called from exactly one
//   site (0x402e0 — "called once from WinMain"), and takes `int mode` in ecx like MX's.
//   .pdata range 0xfb650-0xfcfb7.
// Carries MX's warning too: it re-inits Steam/input/sound and transitions to the UI, so
// calling it mid-game is a soft restart to the menu.
constexpr uintptr_t RVA_CONTENT_INIT = 0xfb650;

// Generic VFS directory walker (out_status, dir, ext, out_buf); GP twin of
// mxb::RVA_SCAN_FOLDER. Pinned two independent ways that agree exactly:
//   1. mxb::SIG_SCAN_FOLDER matches here byte-for-byte — including the same 0x7f8 frame —
//      and is the ONLY match at a .pdata function start in the whole binary.
//   2. In MX it sits 4 .pdata entries before the "%s*.pkz" wrapper; GP's wrapper is
//      0x18f53b, minus 4 entries lands here.
// It also has 3 call sites (0x16020b, 0x237421, 0x2bee1d), matching MX's 3.
constexpr uintptr_t RVA_SCAN_FOLDER = 0x18f150;

// ---- surgical reload: the content-load section of GP's boot init --------------
// The contiguous run of loader calls at 0xfb95a..0xfb9b3 inside RVA_CONTENT_INIT.
//
// GP differs from MX in shape, not in substance: where MX inlines the per-directory
// dance into boot init for some categories (the DIR steps), GP wraps it inside each
// loader — every one zeroes its own list globals and scans both the game dir and the
// mods dir itself. So every GP step is SC and the table needs no z-globals, no
// RELOAD_STR and no RELOAD_MODS.
//
// How each was identified: by the path-format strings it and its callees reference,
// the same signal that names MX's (0x2460 -> "%stracks", 0x1ce00 -> "%styres", ...).
// Corroborated against a reporter's crash log, whose stack traces for the boot track
// scan carry frames 0x13a18 and 0x13a36 — two call sites inside 0x139a0, one per
// directory — with return address 0xfb95f, i.e. the `call 0x139a0` at 0xfb95a.
//
// Boot init's `cmp/jge` bail-out after the bikes loader is not transcribed, matching
// how MX's table treats the same construct.
//
// Deliberately stops before 0x315f0 ("music"/"ogg"): MX's table draws the line at
// content too, and restarting the music is not what a mods reload is for.
// The four marked "boot-corroborated" are the ones a reporter's log pins directly: each
// shows TWO scanner call sites inside the loader (game dir, then the mods dir) under a
// SINGLE boot-init return address, which is exactly the SC shape this table assumes.
// See the "what the reporter log settles" note above. The rest are string-derived only.
constexpr RLStep kReloadSteps[] = {
    {0,0,0,0,0x139A0, "tracks"},              // boot-corroborated (ret 0xfb95f, calls 0x13a18/0x13a36)
    {0,0,0,0,0x34AE0, "tyres"},               // boot-corroborated (ret 0xfb964, calls 0x34b0f/0x34b28)
    {0,0,0,0,0x34080, "rider"},               // boot-corroborated (ret 0xfb969, calls 0x340af/0x340c8)
    {0,0,0,0,0x14D90, "bikes"},               // boot-corroborated (ret 0xfb96e, calls 0x14e12/0x14e29)
    {0,0,0,0,0x31880, "paints\\data.ini"},
    {0,0,0,0,0x32090, "bike paints"},         // boot-corroborated (ret 0xfb98b, call 0x320bf)
    {0,0,0,0,0x32490, "rider\\helmets"},
    {0,0,0,0,0x32F30, "helmet paints"},
    {0,0,0,0,0x344C0, "rider\\riders"},
    {0,0,0,0,0x336A0, "rider paints"},
    {0,0,0,0,0x33A90, "rider\\animations"},
    {0,0,0,0,0x34FD0, "misc\\stands"},
    {0,0,0,0,0x25C50, "misc\\dashes"},
};
constexpr int kReloadStepCount = (int)(sizeof(kReloadSteps) / sizeof(kReloadSteps[0]));

} // namespace gpb

// ============ Kart Racing Pro =================================================
// Same engine again, third build. NOTHING IS DERIVED YET, and that is why this namespace
// is empty rather than populated with plausible numbers.
//
// `kart.exe` is SteamStub-wrapped exactly as `gpbikes.exe` was — `.bind` section, `.text`
// entropy 8.000 — so no RVA can be read out of the shipped file. Unlike GP Bikes there is
// no unpacked copy to work from, so the addresses come from the game itself instead: with
// no content offsets for this title FrostMod pattern-scans `.text` for the scanner and
// logs every scan's call stack (`[sig]` / `[stack]` lines). One boot of Kart Racing Pro
// yields the scanner RVA, one loader RVA per content category, and the boot-init call site
// above them — which is the whole of what `kReloadSteps` and `RVA_CONTENT_INIT` need.
//
// See tasks/kart-racing-pro-port.md for the capture recipe and how to read that log.
//
// What IS settled about this title needs no RE: `.rdata` is unencrypted and carries the
// same plugin export table as the other two, and PiBoSo publishes the ABI in krp_example.c.
// That is where GAME_KRP's plugin identity below comes from, and it is why plugin mode —
// overlay, radar, the session block — works here with the reload still unported.
namespace krp {
// (empty by design — a wrong-but-present address is worse than a missing one)
} // namespace krp

// ============ which title we're attached to ===================================
// The scanner signature is deliberately NOT part of this: GP's scanner prologue is
// byte-identical to MX's, so mxb::SIG_SCAN_FOLDER resolves both games unchanged and the
// existing signature-with-delta fallback keeps working for either.
struct GameOffsets {
    /// Short, stable id — what `frostmod.exe --game <id>` takes. Matches the ids MXB App
    /// uses in its own config, so the two agree on what a title is called.
    const char* id;
    /// Process image name, matched case-insensitively.
    const char* exe;
    /// Product name for logs. Never translated.
    const char* display;
    /// Folder under `Documents\PiBoSo` this title keeps its user content in. Matches the
    /// `user_dir` MXB App uses in `src-tauri/src/game.rs`, so both agree where mods live.
    const char* user_dir;
    /// What `GetModID()` must return inside this title, and the data version that goes with
    /// it. The game compares both against its own build and silently DROPS a plugin that
    /// disagrees, so these are the difference between plugin mode working and the .dlo
    /// being ignored. Taken from PiBoSo's published example for each title
    /// (mxb_example.c / gpb_example.c / krp_example.c).
    const char* plugin_id;
    int plugin_data_version;
    /// Boot content-load routine and the generic directory scanner. BOTH ZERO for a title
    /// whose content offsets have not been derived — see `content_derived()`.
    uintptr_t content_init;
    uintptr_t scan_folder;
    /// The surgical reload's step table for this title, or null when it has not been
    /// derived. Null means reload is REFUSED, not attempted with another title's
    /// addresses — see RequestReload. Never fall back to `mxb::kReloadSteps` here: those
    /// RVAs address a different binary, so replaying them calls arbitrary code and zeroes
    /// arbitrary memory in this one.
    const RLStep* reload_steps;
    int reload_count;
    /// Operands for the DIR steps. Both unused (0) for a table that is entirely SC.
    uintptr_t reload_str;
    uintptr_t reload_mods;
    /// Whether this title's step table has been confirmed to run without taking the game
    /// down. False = derived but not proven, so the reload is REFUSED unless the user
    /// explicitly arms it (`frostmod.exe --unsafe-reload`, for collecting a step-level
    /// log). This is a third state on purpose: a null table means "nothing derived", and
    /// a wrong-but-present table is the more dangerous case — v0.10.0 crashed GP Bikes
    /// with one, and v0.11.0 shipped a GP-specific replacement that crashes it too. A
    /// table only earns `true` by being exercised on the title itself.
    bool reload_verified;
    /// Whether every offset in this file has been derived for this title. False means the
    /// features that need the un-ported groups (server browser filter, master protocol,
    /// direct connect, the in-game bike array) must stay OFF — their MX addresses are
    /// meaningless here, and hooking or reading them would land at a wild location.
    bool offsets_complete;

    /// Whether the two content addresses above are real for this title. A title without
    /// them is not "at RVA 0": `base + 0` is the PE header, and hooking or calling it is a
    /// wild write. Callers gate on this and fall back to a pure signature scan instead —
    /// which is also how a new title's addresses get collected in the first place.
    constexpr bool content_derived() const { return content_init != 0 && scan_folder != 0; }
};

/// Every PiBoSo title in this file reports plugin interface version 9 — mxb_example.c,
/// gpb_example.c and krp_example.c all return the same number. It is the ABI of the
/// callback table itself, which has not changed across the three; the per-title
/// `plugin_data_version` is the one that has.
inline constexpr int kPluginInterfaceVersion = 9;

inline constexpr GameOffsets GAME_MXB = {
    "mxb", "mxbikes.exe", "MX Bikes", "MX Bikes",
    "mxbikes", 8,   // plugin identity, from mxb_example.c
    mxb::RVA_CONTENT_INIT, mxb::RVA_SCAN_FOLDER,
    mxb::kReloadSteps, mxb::kReloadStepCount,
    mxb::RVA_RELOAD_STR, mxb::RVA_RELOAD_MODS,
    true,   // reload_verified: this is the table that has been in players' hands since v0.9
    true,
};

inline constexpr GameOffsets GAME_GPB = {
    "gpb", "gpbikes.exe", "GP Bikes", "GP Bikes",
    // gpb_example.c. FrostMod answered "mxbikes"/8 to every host until v0.15, so GP Bikes
    // dropped the .dlo on sight and plugin mode never worked there — injection did.
    "gpbikes", 12,
    gpb::RVA_CONTENT_INIT, gpb::RVA_SCAN_FOLDER,
    // Entirely SC, so no DIR operands: see gpb::kReloadSteps.
    gpb::kReloadSteps, gpb::kReloadStepCount, 0, 0,
    false,  // reload_verified: it crashed a reporter's game — armed only by --unsafe-reload
    false,
};

inline constexpr GameOffsets GAME_KRP = {
    "krp", "kart.exe", "Kart Racing Pro", "Kart Racing Pro",
    "krp", 6,       // plugin identity, from krp_example.c
    // No content addresses derived — see `namespace krp` above. Zero here is load-bearing:
    // `content_derived()` reads it, and the scanner is resolved by signature scan instead.
    0, 0,
    nullptr, 0, 0, 0,   // no reload table, so RequestReload refuses cleanly
    false,  // reload_verified: there is nothing to verify yet
    false,  // offsets_complete: only the plugin ABI is ported
};

inline constexpr const GameOffsets* ALL_GAMES[] = { &GAME_MXB, &GAME_GPB, &GAME_KRP };


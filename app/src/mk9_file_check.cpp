// mk9-nx 1.0.1: the game files on the SD card against the release's list (mk9_file_check.h).
//
// The list is app/mk9_game_files.txt (tools/game_file_list.py: "<size> <sha256> <path>" a line), compiled in as
// kMk9GameFiles (mk9_builtin_config.h). Two checks, both before the intro holds the display:
//   sizes   every start: each game folder of the list is read with fsDirRead, which gives every entry's size (64 a
//           call; MK9 has 6 folders, so a few milliseconds instead of a stat per file). Catches a file missing or cut
//           short, the usual result of an interrupted copy or extraction.
//   hashes  the start after a crash in the game's code: the SDK's guest crash hook writes the game files opened last
//           (cache/file_check_after_crash.txt) and this start hashes them (libnx's SHA-256) before anything else.
//           Catches a file of the right size with damaged bytes (a failing or fake SD card).
// A bad file: the system's error dialog names it (rex::ShowSimpleMessageBox) and the process ends the way
// windowed_app_main_switch.cpp's ExitProcess does. mk9_file_check = false turns both off (modified game files).

#include "mk9_file_check.h"

#include <rex/cvar.h>

REXCVAR_DEFINE_BOOL(mk9_file_check, true, "MK9",
                    "Switch and Android: check the game files against the release's list (their sizes at every "
                    "start, the SHA-256 of the files open at a crash at the next start) and name a bad one on screen")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);
REXCVAR_DEFINE_INT32(mk9_file_check_test, 0, "MK9",
                     "Tests only: 1 shows an error dialog 2 s into the intro and exits (the intro stops for it), 2 "
                     "writes the crash marker at the 40th game file opened, without crashing (the next start hashes "
                     "those files)")
    .lifecycle(rex::cvar::Lifecycle::kInitOnly);

#if defined(__SWITCH__) && defined(MK9_BUILTIN_CONFIG)

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <switch.h>

#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/system.h>

#include "mk9_builtin_config.h"

extern "C" {
extern u32 __nx_applet_exit_mode;
NX_NORETURN void __libnx_exit(int rc);
}

namespace mk9::file_check {
namespace {

struct GameFile {
  std::string path;  // relative to game_root, '/' separated
  uint64_t size = 0;
  std::array<uint8_t, 32> sha256{};
};

std::string Lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return out;
}

std::vector<GameFile> ParseList() {
  std::vector<GameFile> files;
  std::string_view text = kMk9GameFiles;
  while (!text.empty()) {
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    if (line.empty() || line[0] == '#') {
      continue;
    }
    const size_t a = line.find(' ');
    const size_t b = a == std::string_view::npos ? a : line.find(' ', a + 1);
    if (b == std::string_view::npos || b - a - 1 != 64) {
      continue;
    }
    GameFile f;
    f.size = std::strtoull(std::string(line.substr(0, a)).c_str(), nullptr, 10);
    for (size_t i = 0; i < 32; ++i) {
      f.sha256[i] = uint8_t(std::stoul(std::string(line.substr(a + 1 + 2 * i, 2)), nullptr, 16));
    }
    f.path = std::string(line.substr(b + 1));
    files.push_back(std::move(f));
  }
  return files;
}

// "sdmc:/switch/mk9-nx/game_root" or "/switch/mk9-nx/game_root": the path on the SD's file system.
std::string OnCard(const std::filesystem::path& path) {
  std::string s = path.generic_string();
  if (s.rfind("sdmc:", 0) == 0) {
    s = s.substr(5);
  }
  while (s.size() > 1 && s.back() == '/') {
    s.pop_back();
  }
  return s;
}

std::string Bytes(uint64_t n) {
  std::string digits = std::to_string(n);
  for (int i = int(digits.size()) - 3; i > 0; i -= 3) {
    digits.insert(size_t(i), ",");
  }
  return digits;
}

[[noreturn]] void Exit() {
  REXLOG_INFO("Switch: exiting process (game files)");
  rex::FlushLogging();
  std::fflush(nullptr);
  __nx_applet_exit_mode = 1;
  __libnx_exit(1);
}

[[noreturn]] void ShowAndExit(const std::string& game_root, const std::vector<std::string>& problems) {
  for (const std::string& p : problems) {
    REXLOG_ERROR("[files] {}", p);
  }
  std::string text = "Mortal Kombat cannot start: " + std::to_string(problems.size()) +
                     (problems.size() == 1 ? " game file is" : " game files are") + " missing or damaged in sdmc:" +
                     game_root + ":\n\n";
  for (size_t i = 0; i < problems.size() && i < 8; ++i) {
    text += "- " + problems[i] + "\n";
  }
  if (problems.size() > 8) {
    text += "- and " + std::to_string(problems.size() - 8) + " more (logs/mk9_*.log has them all)\n";
  }
  text += "\nCopy the game_root folder from mk9-nx.zip to the SD card again (on a PC, with a card reader). If files "
          "are damaged again, test the SD card (for example with H2testw).";
  rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error, text);
  Exit();
}

// name (lower case) -> size of the files in one folder; false when the folder cannot be opened.
bool ListFolder(FsFileSystem* fs, const std::string& folder, std::map<std::string, uint64_t>& out) {
  FsDir dir;
  if (R_FAILED(fsFsOpenDirectory(fs, folder.c_str(), FsDirOpenMode_ReadFiles, &dir))) {
    return false;
  }
  std::vector<FsDirectoryEntry> entries(64);
  for (;;) {
    s64 count = 0;
    if (R_FAILED(fsDirRead(&dir, &count, entries.size(), entries.data())) || count <= 0) {
      break;
    }
    for (s64 i = 0; i < count; ++i) {
      out[Lower(entries[size_t(i)].name)] = uint64_t(entries[size_t(i)].file_size);
    }
  }
  fsDirClose(&dir);
  return true;
}

void CheckSizes(const std::string& root, const std::vector<GameFile>& files, std::vector<std::string>& problems) {
  FsFileSystem* fs = fsdevGetDeviceFileSystem("sdmc");
  if (!fs) {
    REXLOG_WARN("[files] no SD file system: sizes not checked");
    return;
  }
  std::map<std::string, std::map<std::string, uint64_t>> folders;  // folder (as listed) -> its files
  std::map<std::string, bool> opened;
  size_t checked = 0;
  for (const GameFile& f : files) {
    // default.xex is left out: the installer also takes one another tool rebuilt (decrypted or decompressed: the same
    // image, another size), and the recompiled game does not run its code.
    if (Lower(f.path) == "default.xex") {
      continue;
    }
    const size_t slash = f.path.rfind('/');
    const std::string folder = slash == std::string::npos ? std::string() : f.path.substr(0, slash);
    const std::string name = Lower(slash == std::string::npos ? f.path : f.path.substr(slash + 1));
    if (!opened.count(folder)) {
      opened[folder] = ListFolder(fs, folder.empty() ? root : root + "/" + folder, folders[folder]);
    }
    const auto& listed = folders[folder];
    const auto it = listed.find(name);
    if (it == listed.end()) {
      problems.push_back(f.path + ": missing");
    } else if (it->second != f.size) {
      problems.push_back(f.path + ": " + Bytes(it->second) + " bytes, should be " + Bytes(f.size));
    }
    ++checked;
  }
  REXLOG_INFO("[files] {} game files: sizes checked in {} folders, {} wrong", checked, folders.size(), problems.size());
}

// The crash hook's marker: the game files opened last, newest first, one relative path a line.
char g_marker[512] = {};
constexpr size_t kSlots = 32;
constexpr size_t kSlotLength = 200;
char g_opened[kSlots][kSlotLength] = {};
std::atomic<uint32_t> g_next{0};

void NoteCrash();

// D:\Asset\Core.xxx (or game:\...) -> Asset/Core.xxx; anything else (saves, UPDATE:, cache) is not a game file.
void NoteOpened(std::string_view guest_path) {
  const size_t colon = guest_path.find(":\\");
  if (colon == std::string_view::npos) {
    return;
  }
  const std::string device = Lower(guest_path.substr(0, colon));
  if (device != "d" && device != "game") {
    return;
  }
  std::string_view rel = guest_path.substr(colon + 2);
  if (rel.empty() || rel.size() >= kSlotLength) {
    return;
  }
  const uint32_t last = g_next.load(std::memory_order_relaxed);
  if (last && std::strncmp(g_opened[(last - 1) % kSlots], rel.data(), rel.size()) == 0 &&
      g_opened[(last - 1) % kSlots][rel.size()] == '\0') {
    return;  // the same file again
  }
  char* slot = g_opened[g_next.fetch_add(1, std::memory_order_relaxed) % kSlots];
  for (size_t i = 0; i < rel.size(); ++i) {
    slot[i] = rel[i] == '\\' ? '/' : rel[i];
  }
  slot[rel.size()] = '\0';
  // Tests (mk9_file_check_test = 2): the crash marker at the 40th game file opened, without a crash. (A thread of its
  // own sleeping 60 s left the whole log empty on the console.)
  if (REXCVAR_GET(mk9_file_check_test) == 2 && g_next.load(std::memory_order_relaxed) == 40) {
    REXLOG_INFO("[files] test: the crash marker written at the 40th game file opened");
    NoteCrash();
  }
}

// From the faulting thread: no allocation, no locks of the game's.
void NoteCrash() {
  if (!g_marker[0]) {
    return;
  }
  std::FILE* f = std::fopen(g_marker, "w");
  if (!f) {
    return;
  }
  const uint32_t next = g_next.load(std::memory_order_acquire);
  const uint32_t count = next < kSlots ? next : uint32_t(kSlots);
  for (uint32_t i = 1; i <= count; ++i) {
    std::fputs(g_opened[(next - i) % kSlots], f);
    std::fputc('\n', f);
  }
  std::fclose(f);
}

constexpr size_t kHashedAtMost = 16;

void CheckHashesAfterCrash(const std::string& root, const std::vector<GameFile>& files,
                           std::vector<std::string>& problems) {
  std::FILE* marker = std::fopen(g_marker, "r");
  if (!marker) {
    return;
  }
  std::vector<std::string> names;
  char line[kSlotLength + 2];
  while (std::fgets(line, sizeof(line), marker)) {
    std::string name(line);
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) {
      name.pop_back();
    }
    if (!name.empty() && std::find(names.begin(), names.end(), Lower(name)) == names.end()) {
      names.push_back(Lower(name));
    }
  }
  std::fclose(marker);
  std::remove(g_marker);  // once: a crash while hashing must not repeat this at every start

  std::map<std::string, const GameFile*> by_name;
  for (const GameFile& f : files) {
    if (Lower(f.path) != "default.xex") {  // (as in CheckSizes)
      by_name[Lower(f.path)] = &f;
    }
  }
  const u64 started = armGetSystemTick();
  std::vector<uint8_t> buffer(1 << 20);
  size_t hashed = 0;
  uint64_t bytes = 0;
  for (const std::string& name : names) {
    const auto it = by_name.find(name);
    if (it == by_name.end() || hashed >= kHashedAtMost) {
      continue;
    }
    const GameFile& f = *it->second;
    ++hashed;
    std::FILE* in = std::fopen((root + "/" + f.path).c_str(), "rb");
    if (!in) {
      problems.push_back(f.path + ": cannot be read");
      continue;
    }
    Sha256Context ctx;
    sha256ContextCreate(&ctx);
    size_t got;
    while ((got = std::fread(buffer.data(), 1, buffer.size(), in)) > 0) {
      sha256ContextUpdate(&ctx, buffer.data(), got);
      bytes += got;
    }
    const bool read_error = std::ferror(in);
    std::fclose(in);
    std::array<uint8_t, 32> digest{};
    sha256ContextGetHash(&ctx, digest.data());
    if (read_error) {
      problems.push_back(f.path + ": cannot be read to the end");
    } else if (digest != f.sha256) {
      problems.push_back(f.path + ": damaged (its bytes differ from the game's)");
    }
  }
  REXLOG_INFO("[files] after a crash: {} game files opened last hashed ({:.1f} MB) in {:.1f} s, {} damaged", hashed,
              double(bytes) / (1024.0 * 1024.0), double(armTicksToNs(armGetSystemTick() - started)) / 1e9,
              problems.size());
}

}  // namespace

void AtStart(const std::filesystem::path& game_root) {
  if (!REXCVAR_GET(mk9_file_check) || game_root.empty()) {
    return;
  }
  const std::vector<GameFile> files = ParseList();
  if (files.empty()) {
    return;
  }
  const std::string root = OnCard(game_root);
  // The marker beside the VFS index: <folder of the NRO>/cache/.
  const std::string cache = OnCard(rex::filesystem::GetExecutableFolder() / "cache");
  std::error_code ec;
  std::filesystem::create_directories(cache, ec);
  std::snprintf(g_marker, sizeof(g_marker), "%s/file_check_after_crash.txt", cache.c_str());

  std::vector<std::string> problems;
  CheckSizes(root, files, problems);
  if (problems.empty()) {
    CheckHashesAfterCrash(root, files, problems);
  }
  if (!problems.empty()) {
    ShowAndExit(root, problems);
  }
  rex::SetFileOpenedHook(&NoteOpened);
  rex::SetGuestCrashHook(&NoteCrash);
}

void TestAfterIntroStarted() {
  switch (REXCVAR_GET(mk9_file_check_test)) {
    case 1:
      svcSleepThread(2'000'000'000);
      REXLOG_INFO("[files] test: an error dialog during the intro");
      rex::ShowSimpleMessageBox(rex::SimpleMessageBoxType::Error,
                                "mk9_file_check_test = 1: a startup error shown while the intro plays.");
      Exit();
    case 2:
      break;  // NoteOpened writes the marker at the 40th game file

    default:
      break;
  }
}

}  // namespace mk9::file_check

#elif defined(__ANDROID__) && defined(MK9_BUILTIN_CONFIG)

// android-port (2026-11-28): the same two checks on a phone. The setup screen (SetupActivity.java) already checks the
// sizes before it starts the game, so this is the second line: a file changed or removed by hand over USB after setup.
// A bad file: SDL's message box names it and points at the setup screen (which the next start opens, because the
// marker cache/setup_needed.txt this leaves makes SetupActivity skip its own fast path).

#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <SDL3/SDL_messagebox.h>

#include <rex/filesystem.h>
#include <rex/logging.h>
#include <rex/system.h>

#include "mk9_builtin_config.h"

namespace mk9::file_check {
namespace {

struct GameFile {
  std::string path;
  uint64_t size = 0;
  std::array<uint8_t, 32> sha256{};
};

std::string Lower(std::string_view text) {
  std::string out(text);
  std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) { return char(std::tolower(c)); });
  return out;
}

std::vector<GameFile> ParseList() {
  std::vector<GameFile> files;
  std::string_view text = kMk9GameFiles;
  while (!text.empty()) {
    const size_t end = text.find('\n');
    std::string_view line = text.substr(0, end);
    text = end == std::string_view::npos ? std::string_view() : text.substr(end + 1);
    if (line.empty() || line[0] == '#') {
      continue;
    }
    const size_t a = line.find(' ');
    const size_t b = a == std::string_view::npos ? a : line.find(' ', a + 1);
    if (b == std::string_view::npos || b - a - 1 != 64) {
      continue;
    }
    GameFile f;
    f.size = std::strtoull(std::string(line.substr(0, a)).c_str(), nullptr, 10);
    for (size_t i = 0; i < 32; ++i) {
      f.sha256[i] = uint8_t(std::stoul(std::string(line.substr(a + 1 + 2 * i, 2)), nullptr, 16));
    }
    f.path = std::string(line.substr(b + 1));
    files.push_back(std::move(f));
  }
  return files;
}

std::string Bytes(uint64_t n) {
  std::string digits = std::to_string(n);
  for (int i = int(digits.size()) - 3; i > 0; i -= 3) {
    digits.insert(size_t(i), ",");
  }
  return digits;
}

// A small SHA-256 (FIPS 180-4), only for the after-crash hashes: bionic has none and the SDK's copy is not exported.
class Sha256 {
 public:
  Sha256() { Reset(); }
  void Update(const uint8_t* data, size_t n) {
    total_ += n;
    while (n) {
      const size_t take = std::min(n, size_t(64) - fill_);
      std::memcpy(block_ + fill_, data, take);
      fill_ += take;
      data += take;
      n -= take;
      if (fill_ == 64) {
        Compress(block_);
        fill_ = 0;
      }
    }
  }
  std::array<uint8_t, 32> Final() {
    const uint64_t bits = total_ * 8;
    const uint8_t pad = 0x80;
    Update(&pad, 1);
    const uint8_t zero = 0;
    while (fill_ != 56) {
      Update(&zero, 1);
    }
    uint8_t len[8];
    for (int i = 0; i < 8; ++i) {
      len[i] = uint8_t(bits >> (56 - 8 * i));
    }
    Update(len, 8);
    std::array<uint8_t, 32> out{};
    for (int i = 0; i < 8; ++i) {
      for (int j = 0; j < 4; ++j) {
        out[size_t(4 * i + j)] = uint8_t(h_[i] >> (24 - 8 * j));
      }
    }
    return out;
  }

 private:
  static uint32_t R(uint32_t x, int n) { return (x >> n) | (x << (32 - n)); }
  void Reset() {
    static constexpr uint32_t kInit[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                          0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    std::memcpy(h_, kInit, sizeof(h_));
    fill_ = 0;
    total_ = 0;
  }
  void Compress(const uint8_t* b) {
    static constexpr uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) {
      w[i] = uint32_t(b[4 * i]) << 24 | uint32_t(b[4 * i + 1]) << 16 | uint32_t(b[4 * i + 2]) << 8 | b[4 * i + 3];
    }
    for (int i = 16; i < 64; ++i) {
      const uint32_t s0 = R(w[i - 15], 7) ^ R(w[i - 15], 18) ^ (w[i - 15] >> 3);
      const uint32_t s1 = R(w[i - 2], 17) ^ R(w[i - 2], 19) ^ (w[i - 2] >> 10);
      w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = h_[0], bb = h_[1], c = h_[2], d = h_[3], e = h_[4], f = h_[5], g = h_[6], h = h_[7];
    for (int i = 0; i < 64; ++i) {
      const uint32_t t1 = h + (R(e, 6) ^ R(e, 11) ^ R(e, 25)) + ((e & f) ^ (~e & g)) + k[i] + w[i];
      const uint32_t t2 = (R(a, 2) ^ R(a, 13) ^ R(a, 22)) + ((a & bb) ^ (a & c) ^ (bb & c));
      h = g;
      g = f;
      f = e;
      e = d + t1;
      d = c;
      c = bb;
      bb = a;
      a = t1 + t2;
    }
    h_[0] += a;
    h_[1] += bb;
    h_[2] += c;
    h_[3] += d;
    h_[4] += e;
    h_[5] += f;
    h_[6] += g;
    h_[7] += h;
  }
  uint32_t h_[8];
  uint8_t block_[64];
  size_t fill_;
  uint64_t total_;
};

std::string g_setup_marker;

[[noreturn]] void ShowAndExit(const std::string& game_root, const std::vector<std::string>& problems) {
  for (const std::string& p : problems) {
    REXLOG_ERROR("[files] {}", p);
  }
  std::string text = std::to_string(problems.size()) +
                     (problems.size() == 1 ? " game file is" : " game files are") + " missing or damaged in " +
                     game_root + ":\n\n";
  for (size_t i = 0; i < problems.size() && i < 8; ++i) {
    text += "- " + problems[i] + "\n";
  }
  if (problems.size() > 8) {
    text += "- and " + std::to_string(problems.size() - 8) + " more (logs/ has them all)\n";
  }
  text += "\nStart the app again: the setup screen opens, so you can extract your .iso again (it keeps the files "
          "that are already right).";
  if (std::FILE* m = std::fopen(g_setup_marker.c_str(), "w")) {
    for (const std::string& p : problems) {
      std::fprintf(m, "%s\n", p.c_str());
    }
    std::fclose(m);
  }
  rex::FlushLogging();
  SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Mortal Kombat cannot start", text.c_str(), nullptr);
  std::fflush(nullptr);
  std::_Exit(1);
}

// Android's file systems (FUSE over sdcardfs/ext4) are case sensitive: look the name up case-insensitively, as
// the game's VFS does.
void CheckSizes(const std::filesystem::path& root, const std::vector<GameFile>& files,
                std::vector<std::string>& problems) {
  std::map<std::string, std::map<std::string, uint64_t>> folders;
  size_t checked = 0;
  for (const GameFile& f : files) {
    if (Lower(f.path) == "default.xex") {  // (as on the Switch: a rebuilt xex has another size)
      continue;
    }
    const size_t slash = f.path.rfind('/');
    const std::string folder = slash == std::string::npos ? std::string() : f.path.substr(0, slash);
    const std::string name = Lower(slash == std::string::npos ? f.path : f.path.substr(slash + 1));
    auto [it_folder, inserted] = folders.try_emplace(folder);
    if (inserted) {
      std::error_code ec;
      for (std::filesystem::directory_iterator it(folder.empty() ? root : root / folder, ec), end;
           !ec && it != end; it.increment(ec)) {
        std::error_code sec;
        if (it->is_regular_file(sec)) {
          it_folder->second[Lower(it->path().filename().string())] = uint64_t(it->file_size(sec));
        }
      }
    }
    const auto& listed = it_folder->second;
    const auto it = listed.find(name);
    if (it == listed.end()) {
      problems.push_back(f.path + ": missing");
    } else if (it->second != f.size) {
      problems.push_back(f.path + ": " + Bytes(it->second) + " bytes, should be " + Bytes(f.size));
    }
    ++checked;
  }
  REXLOG_INFO("[files] {} game files: sizes checked in {} folders, {} wrong", checked, folders.size(), problems.size());
}

char g_marker[512] = {};
constexpr size_t kSlots = 32;
constexpr size_t kSlotLength = 200;
char g_opened[kSlots][kSlotLength] = {};
std::atomic<uint32_t> g_next{0};

void NoteCrash() {
  if (!g_marker[0]) {
    return;
  }
  std::FILE* f = std::fopen(g_marker, "w");
  if (!f) {
    return;
  }
  const uint32_t next = g_next.load(std::memory_order_acquire);
  const uint32_t count = next < kSlots ? next : uint32_t(kSlots);
  for (uint32_t i = 1; i <= count; ++i) {
    std::fputs(g_opened[(next - i) % kSlots], f);
    std::fputc('\n', f);
  }
  std::fclose(f);
}

void NoteOpened(std::string_view guest_path) {
  const size_t colon = guest_path.find(":\\");
  if (colon == std::string_view::npos) {
    return;
  }
  const std::string device = Lower(guest_path.substr(0, colon));
  if (device != "d" && device != "game") {
    return;
  }
  std::string_view rel = guest_path.substr(colon + 2);
  if (rel.empty() || rel.size() >= kSlotLength) {
    return;
  }
  const uint32_t last = g_next.load(std::memory_order_relaxed);
  if (last && std::strncmp(g_opened[(last - 1) % kSlots], rel.data(), rel.size()) == 0 &&
      g_opened[(last - 1) % kSlots][rel.size()] == '\0') {
    return;
  }
  char* slot = g_opened[g_next.fetch_add(1, std::memory_order_relaxed) % kSlots];
  for (size_t i = 0; i < rel.size(); ++i) {
    slot[i] = rel[i] == '\\' ? '/' : rel[i];
  }
  slot[rel.size()] = '\0';
}

void CheckHashesAfterCrash(const std::filesystem::path& root, const std::vector<GameFile>& files,
                           std::vector<std::string>& problems) {
  std::FILE* marker = std::fopen(g_marker, "r");
  if (!marker) {
    return;
  }
  std::vector<std::string> names;
  char line[kSlotLength + 2];
  while (std::fgets(line, sizeof(line), marker)) {
    std::string name(line);
    while (!name.empty() && (name.back() == '\n' || name.back() == '\r')) {
      name.pop_back();
    }
    if (!name.empty() && std::find(names.begin(), names.end(), Lower(name)) == names.end()) {
      names.push_back(Lower(name));
    }
  }
  std::fclose(marker);
  std::remove(g_marker);
  std::map<std::string, const GameFile*> by_name;
  for (const GameFile& f : files) {
    if (Lower(f.path) != "default.xex") {
      by_name[Lower(f.path)] = &f;
    }
  }
  const auto started = std::chrono::steady_clock::now();
  std::vector<uint8_t> buffer(1 << 20);
  size_t hashed = 0;
  for (const std::string& name : names) {
    const auto it = by_name.find(name);
    if (it == by_name.end() || hashed >= 16) {
      continue;
    }
    const GameFile& f = *it->second;
    ++hashed;
    std::FILE* in = std::fopen((root / f.path).c_str(), "rb");
    if (!in) {
      problems.push_back(f.path + ": cannot be read");
      continue;
    }
    Sha256 sha;
    size_t got;
    while ((got = std::fread(buffer.data(), 1, buffer.size(), in)) > 0) {
      sha.Update(buffer.data(), got);
    }
    const bool read_error = std::ferror(in);
    std::fclose(in);
    if (read_error) {
      problems.push_back(f.path + ": cannot be read to the end");
    } else if (sha.Final() != f.sha256) {
      problems.push_back(f.path + ": damaged (its bytes differ from the game's)");
    }
  }
  REXLOG_INFO("[files] after a crash: {} game files hashed in {:.1f} s, {} damaged", hashed,
              std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count(), problems.size());
}

}  // namespace

void AtStart(const std::filesystem::path& game_root) {
  if (!REXCVAR_GET(mk9_file_check) || game_root.empty()) {
    return;
  }
  const std::vector<GameFile> files = ParseList();
  if (files.empty()) {
    return;
  }
  const auto cache = rex::filesystem::GetExecutableFolder() / "cache";
  std::error_code ec;
  std::filesystem::create_directories(cache, ec);
  std::snprintf(g_marker, sizeof(g_marker), "%s/file_check_after_crash.txt", cache.c_str());
  g_setup_marker = (cache / "setup_needed.txt").string();
  std::vector<std::string> problems;
  CheckSizes(game_root, files, problems);
  if (problems.empty()) {
    CheckHashesAfterCrash(game_root, files, problems);
  }
  if (!problems.empty()) {
    ShowAndExit(game_root.string(), problems);
  }
  rex::SetFileOpenedHook(&NoteOpened);
  rex::SetGuestCrashHook(&NoteCrash);
}

void TestAfterIntroStarted() {}

}  // namespace mk9::file_check

#else

namespace mk9::file_check {
void AtStart(const std::filesystem::path&) {}
void TestAfterIntroStarted() {}
}  // namespace mk9::file_check

#endif

// android-port (2026-11-28): a long-lived DXC process for XenosRecomp on hosts with no native DXC (aarch64 Linux).
// Built for x86_64 and run under an emulator (box64) next to the x86_64 libdxcompiler.so, it compiles every shader
// XenosRecomp sends over its stdin, so the per-process start-up of the dxc CLI is paid once, not 19,000 times.
//
// Protocol (native endianness, both sides on one machine):
//   request:  u32 'DXCQ', u32 argc, u32 args_bytes, u32 source_bytes, args (argc NUL-terminated UTF-8), source
//   response: u32 status (0 ok, 1 failed), u32 bytes, then the object (ok) or DXC's error text (failed)
// Build: clang++ --target=x86_64-linux-gnu --sysroot=<x86_64 sysroot> -O2 -I<dxc include dir> dxc_server.cpp -ldl
#include <dlfcn.h>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <string>
#include <vector>
#include <dxc/dxcapi.h>

static bool ReadAll(void *dst, size_t n) {
  auto *p = static_cast<uint8_t *>(dst);
  while (n) {
    const size_t got = fread(p, 1, n, stdin);
    if (!got) return false;
    p += got;
    n -= got;
  }
  return true;
}

static void Reply(uint32_t status, const void *data, uint32_t bytes) {
  const uint32_t header[2] = {status, bytes};
  fwrite(header, 4, 2, stdout);
  if (bytes) fwrite(data, 1, bytes, stdout);
  fflush(stdout);
}

int main(int argc, char **argv) {
  const char *lib = argc > 1 ? argv[1] : "libdxcompiler.so";
  void *handle = dlopen(lib, RTLD_NOW);
  if (!handle) { fprintf(stderr, "dxc_server: %s\n", dlerror()); return 1; }
  auto create = reinterpret_cast<DxcCreateInstanceProc>(dlsym(handle, "DxcCreateInstance"));
  IDxcCompiler3 *compiler = nullptr;
  if (!create || FAILED(create(CLSID_DxcCompiler, __uuidof(IDxcCompiler3), reinterpret_cast<void **>(&compiler)))) {
    fprintf(stderr, "dxc_server: DxcCreateInstance failed\n");
    return 1;
  }
  for (;;) {
    uint32_t header[4];
    if (!ReadAll(header, sizeof(header))) return 0;
    if (header[0] != 0x51435844u) { fprintf(stderr, "dxc_server: bad request\n"); return 1; }
    std::vector<char> args(header[2]);
    std::string source(header[3], '\0');
    if (!ReadAll(args.data(), args.size()) || !ReadAll(source.data(), source.size())) return 1;
    std::vector<std::wstring> wide;
    for (size_t pos = 0, i = 0; i < header[1] && pos < args.size(); ++i) {
      const char *s = args.data() + pos;
      const size_t len = strnlen(s, args.size() - pos);
      wide.emplace_back(s, s + len);
      pos += len + 1;
    }
    std::vector<LPCWSTR> argp;
    for (auto &w : wide) argp.push_back(w.c_str());
    DxcBuffer buffer{source.data(), source.size(), 0};
    IDxcResult *result = nullptr;
    HRESULT hr = compiler->Compile(&buffer, argp.data(), uint32_t(argp.size()), nullptr, __uuidof(IDxcResult),
                                   reinterpret_cast<void **>(&result));
    HRESULT status = hr;
    if (SUCCEEDED(hr) && result) result->GetStatus(&status);
    if (SUCCEEDED(hr) && result && SUCCEEDED(status)) {
      IDxcBlob *object = nullptr;
      result->GetOutput(DXC_OUT_OBJECT, __uuidof(IDxcBlob), reinterpret_cast<void **>(&object), nullptr);
      if (object) {
        Reply(0, object->GetBufferPointer(), uint32_t(object->GetBufferSize()));
        object->Release();
      } else {
        Reply(1, "no object", 9);
      }
    } else {
      std::string text = "compile failed";
      if (result && result->HasOutput(DXC_OUT_ERRORS)) {
        IDxcBlobUtf8 *errors = nullptr;
        result->GetOutput(DXC_OUT_ERRORS, __uuidof(IDxcBlobUtf8), reinterpret_cast<void **>(&errors), nullptr);
        if (errors) { text = errors->GetStringPointer(); errors->Release(); }
      }
      Reply(1, text.data(), uint32_t(text.size()));
    }
    if (result) result->Release();
  }
}

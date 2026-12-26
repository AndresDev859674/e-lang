---
name: windows-pe-and-nsis
description: Working on E//'s built-in COFF/PE32/PE32+ linker, Windows kernel32 runtime helpers, PE header compatibility (NT 5.1/5.2, msvcrt), the matte-dark NSIS installer theme/Win32 coloring, and installer BMP/ICO asset rules.
---

# Windows PE linking and NSIS installer

Use this skill for anything touching `src/platform/pe_linker.c/.h`,
`src/platform/platform_win32.c`, `src/platform/platform_win64.c`, Windows
toolchain dispatch in `src/platform/toolchain.c`, `src/codegen/emit_x86_64_bin.c`
PE output, `etc/installer_win.nsi`, installer assets under `assets/installer/`,
and Windows packaging/tests. Also read
`.agents/skills/abi-and-backends/SKILL.md` for Win32/Win64 ABIs.

## 1. Built-in PE linker (`src/platform/pe_linker.c` / `.h`)

`pe_link_coff(obj_path, exe_path, is_64, err, err_size)` is a strict-C99 COFF
reader and PE writer with no libc/CRT in the output. It reads NASM `-f win32` or
`-f win64` COFF objects and imports from `kernel32.dll` only (E// generated
programs use Win32 APIs directly via `kernel32.dll`; msvcrt compatibility is a
toolchain-build concern, see section 4).

### Layout produced

1. **Headers**: DOS header + stub, PE signature, COFF file header, optional
   header (PE32 for i386, PE32+ for AMD64), section table.
2. **`.text`**: object code, then one 16-byte import jump thunk per kernel32
   symbol (`jmp [IAT]` on i386, `jmp [rip+disp]` on x86-64).
3. **`.rdata`**: object read-only data (`R` sections, e.g. `.rdata`/`.rodata`),
   then import directory: import descriptor(s), INT, IAT, hint/name entries, and
   the `"kernel32.dll"` string.
4. **`.data`**: writable initialized data (`W` classes).
5. **`.bss`**: uninitialized data, no file bytes (`SizeOfRawData = 0` and
   `PointerToRawData = 0`).

Image bases: `PE_IMAGE_BASE32 = 0x00400000`, `PE_IMAGE_BASE64 = 0x140000000`.
Section/raw/file alignment is page/sector-friendly; keep `SizeOfImage`,
`SizeOfHeaders`, `SizeOfCode`, `SizeOfInitializedData`, `SizeOfUninitializedData`
consistent with section layout. Zero-sized `.bss` must clear `PointerToRawData`
so Windows XP accepts the image.

### COFF parsing and symbols

- Parse COFF header (machine, section count, symbol table pointer/count,
  optional header), section headers, string table, symbol table including
  auxiliary entries.
- `section_class` groups sections by characteristics/name (`.text`, `.rdata`/
  `.rodata`, `.data`, `.bss`); normalize names via `coff_name` (inline 8-byte or
  string-table offset).
- `undecorate` strips leading underscores and i386 `@N` stdcall suffixes so
  `_GetStdHandle@4` resolves to import `GetStdHandle`.
- `collect_imports` scans undefined external symbols and binds them to
  `kernel32.dll` imports (cap checked; error `"too many kernel32 imports"`).
  Keep imports limited to what the platform helper actually emits.
- `resolve_symbol` resolves defined symbols by section base + value, handles
  relocatable/absolute cases, and fails with a clear error for unresolved or
  unsupported symbols.
- `find_entry` resolves entry symbol: `_start` for win64, `_main` for win32,
  with `main` fallback. Missing entry is a hard error.

### Relocations (`apply_relocations` / `canonical_reloc`)

Canonical kinds: `PE_REL_REL32`, `PE_REL_ADDR64`, `PE_REL_ADDR32`,
`PE_REL_ADDR32NB`, `PE_REL_SECTION`.

AMD64:
- `IMAGE_REL_AMD64_ADDR64 (0x0001)` → `PE_REL_ADDR64`
- `ADDR32 (0x0002)` → `ADDR32`
- `ADDR32NB (0x0003)` → `ADDR32NB`
- `REL32 (0x0004)` and `REL32_1..REL32_5 (0x0005..0x0009)` → `REL32` with
  extra `1..5` byte offset adjustment.

i386:
- `IMAGE_REL_I386_DIR32 (0x0006)` → `ADDR32`
- `DIR32NB (0x0007)` → `ADDR32NB`
- `SECTION (0x000A)` → `SECTION`
- `REL32 (0x0014)` → `REL32`

Always read/write little-endian via `rd16/rd32/rd64`, `wr16/wr32/wr64`; add
addends correctly; compute image-base-relative values for `ADDR32`/`ADDR64` and
RVA-only for `*NB`; bounds-check relocation offsets and section contents before
patching; return descriptive `err` strings.

### Header compatibility

- **PE32+ (64-bit)**: OS version `5.2` (`MajorOperatingSystemVersion=5`,
  `MinorOperatingSystemVersion=2`), subsystem version `5.2` (Windows XP x64 /
  Server 2003 baseline).
- **PE32 (32-bit)**: OS version `5.1`, subsystem version `5.1` (Windows XP
  baseline).
- Subsystem is Windows GUI/CUI as appropriate; keep optional-header fields
  (`SizeOfHeaders`, `CheckSum`, DLL characteristics, stack/heap sizes, import
  directory RVA/size, `NumberOfRvaAndSizes`) filled consistently.
- Preserve NT 5.1/5.2 compatibility when editing both `pe_linker.c` and the
  `-nn` PE32+ writer in `emit_x86_64_bin.c`; tests assert PE32/PE32+ file type
  and Wine (when installed) runs the binaries.

### Linker selection (`toolchain.c`)

`platform_win32_assemble_and_link` / `platform_win64_assemble_and_link` run NASM
then `ess_link_windows`:
- `--linker=builtin|zig|ld` or `ESS_LINKER` environment variable; default
  `builtin` → `pe_link_coff`.
- `ld` uses GNU MinGW ld (`-m i386pe -e _main ... -lkernel32` for win32,
  `-m i386pep -e _start ... -lkernel32` for win64).
- `zig` uses `zig cc` as linker.
Keep quoting via `ess_shell_quote` and report tool/linker failures clearly.

## 2. Windows runtime platform layers

`platform_win32.c` (PE32, entry `_main`, `_WinMain`-free) and
`platform_win64.c` (PE32+, entry `_start`) emit NASM that imports kernel32 and
wraps it in the E// helper ABI:

- Imports win32 (stdcall, decorated):
  `_GetStdHandle@4`, `_WriteFile@20`, `_VirtualAlloc@16`, `_VirtualFree@12`,
  `_ExitProcess@4`, `_CreateFileA@28`, `_ReadFile@20`, `_CloseHandle@4`.
- Imports win64 (undecorated, MS x64 ABI): `GetStdHandle`, `WriteFile`,
  `VirtualAlloc`, `VirtualFree`, `ExitProcess`, `CreateFileA`, `ReadFile`,
  `CloseHandle`.
- Helpers: `ess_exit`, `ess_sys_write`, `ess_sys_open`, `ess_sys_read`,
  `ess_sys_close`, `ess_arena_create`, `ess_arena_destroy`,
  `ess_arena_overflow`; unsupported net/process helpers return `-1`.
- Constants: handles `STD_OUTPUT_HANDLE=-11`, `STD_ERROR_HANDLE=-12`;
  `MEM_COMMIT|MEM_RESERVE=0x3000`, `MEM_RELEASE=0x8000`,
  `PAGE_READWRITE=4`; `GENERIC_READ=0x80000000`, `OPEN_EXISTING=3`,
  `FILE_ATTRIBUTE_NORMAL=0x80`, share read/write `3`.
- `ess_sys_open` uses `CreateFileA` read-only mode (0/3 flags); returns -1 on
  `INVALID_HANDLE_VALUE`; `ess_sys_write` maps fd 1 → stdout and fd 2 → stderr.
- Win64 must maintain 32-byte shadow space and 16-byte alignment before every
  call; callee-saved registers (`rbx`, `rbp`, `rdi`, `rsi`, `rsp`, `r12-r15`)
  must be preserved across helpers.
- Win32 generated code keeps the compiler's internal ABI; helper wrappers push
  stdcall arguments right-to-left and rely on callee cleanup.
- `win64` reuses `codegen_x86_64.c` with `codegen_x86_64_set_ms_abi(1)`; args in
  `rcx, rdx, r8, r9`, shadow space, stack args at `[rbp+48+...]`.
- `win32` reuses `codegen_x86_32.c`, stack args/result `eax`, entry `_main`.
- `-nn --target=win64` writes PE32+ directly via `emit_x86_64_bin.c`; when
  changing PE header fields or import thunk layout, update both writers and
  verify `file` reports `PE32+ executable`.

## 3. NSIS installer (`etc/installer_win.nsi`)

Built by CI with `makensis -DARCH=<amd64|i386> -DOUT_FILE=<abs .exe>
-DSRC_DIR=<repo root> etc/installer_win.nsi`. `VERSION` is currently `0.6.0`
and `VERSION4` `0.6.0.0` (check/sync with repository version when releasing).
Unicode installer, `SetCompressor /SOLID lzma`, per-user install
(`RequestExecutionLevel user`, `InstallDir $LOCALAPPDATA\Programs\e-lang`), no
UAC prompt.

### Pages and behavior

- Pages: Welcome (custom `WelcomeShow`), License (`${SRC_DIR}/LICENSE`, custom
  `LicenseShow`), Components (`ComponentsShow`), Directory (`DirectoryShow`),
  Install (`InstFilesShow`), Finish (`FinishShow`); uninstaller pages Confirm +
  InstFiles with `uninstall_banner.bmp`.
- Branding: `Name "E// ${VERSION} (${ARCH})"`, `BrandingText`, version resource
  via `VIProductVersion`, `VIAddVersionKey` (ProductName, ProductVersion,
  FileDescription, etc.), `MUI_ABORTWARNING`, `MUI_FINISHPAGE_NOAUTOCLOSE`.
- Sections:
  - `SecCore` (`SectionIn RO`) installs `essc.exe`, `essvm.exe`, `nasm.exe`,
    `LICENSE`, `LICENSE.nasm`, `README.md`, writes `Uninstall.exe`, registers
    `HKCU\Software\e-lang` InstallDir and
    `HKCU\Software\Microsoft\Windows\CurrentVersion\Uninstall\E-lang`
    (`DisplayName`, `DisplayVersion`, `Publisher`, `URLInfoAbout`,
    `InstallLocation`, `DisplayIcon`, `UninstallString`,
    `QuietUninstallString`, `NoModify`, `NoRepair`, `EstimatedSize`).
  - `SecDocs` installs `docs/*.*` and `examples/*.*`.
  - `SecPath` calls `AddToPath` (`HKCU\Environment\Path` append without
    duplicates, broadcast `WM_SETTINGCHANGE`); uninstaller uses
    `un.RemoveFromPath`.
- Uninstaller removes installed files/dirs and deletes both registry keys.
- Component descriptions via `MUI_FUNCTION_DESCRIPTION_BEGIN/END`.

### Matte-dark theme — do not regress

- **Disable OS visual styles** with `XPStyle off` so controls render flat; also
  call `DisableTheme` on controls using `System::Call
  'uxtheme::SetWindowTheme(p r1, w "", w "")'`.
- Palette: window background `#1E1E1E` (`0x1E1E1E`), panel/control dark
  `#252526`/`0x2A2A2A`, field dark `0x161616`, primary text `#EAEAEA`, muted
  text `#888888`, coral progress/bar accent passed as BGR `0x384AC9`
  (`PBM_SETBARCOLOR`, note Win32 COLORREF values are `0x00BBGGRR`). Keep `#` vs
  `0x` forms correct (`MUI_BGCOLOR "1E1E1E"`, `MUI_TEXTCOLOR "EAEAEA"`).
- Use `SetCtlColors <hwnd> <textcolor> <bgcolor>` on MUI pages/buttons/text,
  including license text (`EM_SETBKGNDCOLOR 0x0443`, `EM_SETCHARFORMAT 0x0444`
  with `CHARFORMAT` struct via `System::Call '*(i 92, ...)'`,
  `dwMask=0x40000000`, color `0xEAEAEA`, `SCF_ALL=4`), components list
  (`LVM_SETBKCOLOR`/`LVM_SETTEXTCOLOR` messages `0x111D`/`0x111E` or similar),
  progress bar (`PBM_SETBKCOLOR 0x2001`, `PBM_SETBARCOLOR 0x0409`), and install
  log (`LVM_SETBKCOLOR 0x1001`, `LVM_SETTEXTBKCOLOR 0x1026`,
  `LVM_SETTEXTCOLOR 0x1024`).
- Components page shows a description static control created with
  `System::Call 'user32::CreateWindowExW(...)'` and positioned relative to the
  list via `GetWindowRect`/`ScreenToClient`; keep it colored with
  `SetCtlColors`.
- Keep `SetDarkColors` called from every `*Show` page callback so navigation
  does not flash light controls. Verify with `makensis` in a Windows CI-like
  container and, where possible, run the installer under Wine.

## 4. Windows toolchain / compatibility notes

- Windows CI (`.github/workflows/main.yml`, `.drone.yml`) builds `essc.exe` and
  `essvm.exe` with MinGW (`x86_64-w64-mingw32-gcc` / `i686-w64-mingw32-gcc`)
  linked against `msvcrt.dll`, avoiding `api-ms-win-crt-*` / UCRT dependencies.
  For 32-bit builds CI sets
  `LDFLAGS="-Wl,--major-os-version,5,--minor-os-version,1,--major-subsystem-version,5,--minor-subsystem-version,1"`
  (NT 5.1 subsystem compatibility for XP).
- `nasm.exe` is built from source (2.16.03) with the same MinGW toolchain and
  msvcrt for standard/zig/installer variants; `LICENSE.nasm` must be shipped
  with it. `-minimal` ZIPs omit `nasm.exe` and `LICENSE.nasm`.
- `zig.exe` optional variant ships `zig.exe`, `LICENSE.zig`, and a marker
  `zig/lib/std/README.txt` (not the full Zig stdlib).
- Installer variants are built alongside ZIPs; artifact names follow
  `e-lang-windows-amd64-installer.exe`, `e-lang-windows-386-installer.exe`.
- Do not add UCRT-enabled tools to Windows bundles or new DLL imports to
  generated E// programs; generated programs import only `kernel32.dll`.

## 5. Installer artwork rules (`assets/installer/`)

NSIS MUI on Windows is picky about bitmap format; current files are validated
as:

| File | Role | Required format |
| --- | --- | --- |
| `banner.bmp` | Welcome/Finish sidebar bitmap (`MUI_WELCOMEFINISHPAGE_BITMAP`, `..._NOSTRETCH`) | 164×314, strict 24-bit BMP v3 (BITMAPINFOHEADER, 40-byte header, pixel offset 54, uncompressed BI_RGB, no alpha) |
| `uninstall_banner.bmp` | Uninstaller welcome/finish sidebar | 164×314, 24-bit BMP v3 |
| `logo_header.bmp` | Header image top-right (`MUI_HEADERIMAGE_RIGHT`) | 150×57, 24-bit BMP v3, offset 54 |
| `logo.ico` | Installer icon (`MUI_ICON`) | Multi-size Windows ICO (16×16 8-bit, 32×32 32-bit, etc.) |
| `uninstall.ico` | Uninstaller icon (`MUI_UNICON`) | Multi-size Windows ICO |

Rules:
- Do not save BMPs with 32-bit alpha, BITMAPV4/V5 headers, RLE compression, or
  wrong dimensions; `file` must report `PC bitmap, Windows 3.x format,
  <w> x <h> x 24`. Rows are padded to 4-byte boundaries; `bisizeimage` matches
  padded width × height (164×3=492 → 154488 bytes for 314 rows; 150×3=450 padded
  to 452 → 25764 bytes for 57 rows; files are 154542 and 25818 bytes
  respectively).
- Keep the coral/dark palette consistent with README branding; if replacing
  icons, preserve 16×16 and 32×32 entries (and larger if present) and verify
  `makensis` accepts them.
- Update `etc/installer_win.nsi` paths/defines if asset names change; do not
  commit stray source art into `assets/installer/` unless it is shipped.

## 6. Verify before finishing

```console
make clean && make && make test
make test-win32 test-win64        # PE32/PE32+ shapes, imports, Wine if present
make test-no-nasm                 # -nn --target=win64 PE32+ + ELF64; other targets rejected
./essc --target=win64 --emit-asm examples/hello.ess -o build/hello_win64
file build/hello_win64.exe         # PE32+ executable
./essc --target=win32 examples/arena_test.ess -o build/arena_win32
file build/arena_win32.exe         # PE32 executable
# Installer (Linux with nsis installed):
makensis -DARCH=amd64 -DOUT_FILE="$PWD/build/e-lang-windows-amd64-installer.exe" \
  -DSRC_DIR="$PWD" etc/installer_win.nsi
file assets/installer/*.bmp assets/installer/*.ico
```

If Wine is unavailable, report that runtime execution was not verified and
rely on PE header/import `file`/grep checks. Never weaken the XP/Vista header
compatibility or import whitelist to make a test pass.

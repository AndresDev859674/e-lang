; E// Windows installer (NSIS).
; Build from the repository root:
;   makensis -DARCH=amd64 -DOUT_FILE=/abs/path/e-lang-windows-amd64-installer.exe \
;            -DSRC_DIR=/abs/path/to/repo etc/installer_win.nsi
;
; Installs per user into %LOCALAPPDATA%\Programs\e-lang (no UAC prompt),
; adds the directory to the user PATH, and registers an uninstaller.

Unicode true

!include "MUI2.nsh"
!include "LogicLib.nsh"
!include "WinMessages.nsh"

!ifndef ARCH
  !define ARCH "amd64"
!endif
!ifndef OUT_FILE
  !define OUT_FILE "e-lang-windows-installer.exe"
!endif
!ifndef SRC_DIR
  !define SRC_DIR "."
!endif

!define VERSION "0.4.0"
!define VERSION4 "0.4.0.0"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\E-lang"
!define APP_KEY "Software\e-lang"

Name "E// ${VERSION} (${ARCH})"
OutFile "${OUT_FILE}"
InstallDir "$LOCALAPPDATA\Programs\e-lang"
InstallDirRegKey HKCU "${APP_KEY}" "InstallDir"
RequestExecutionLevel user
SetCompressor /SOLID lzma
ShowInstDetails show
ShowUninstDetails show

VIProductVersion "${VERSION4}"
VIAddVersionKey "ProductName" "E//"
VIAddVersionKey "ProductVersion" "${VERSION}"
VIAddVersionKey "FileVersion" "${VERSION4}"
VIAddVersionKey "FileDescription" "E// compiler and VM installer"
VIAddVersionKey "LegalCopyright" "BSD-2-Clause"
VIAddVersionKey "CompanyName" "E// (e-lang) authors"

!define MUI_ABORTWARNING
!define MUI_FINISHPAGE_NOAUTOCLOSE
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

!insertmacro MUI_LANGUAGE "English"

; Finds a substring. Call with: Push "haystack"; Push "needle";
; Call StrFind; Pop $result   ($result is the byte index or -1).
; The same body is emitted for the uninstaller with Call un.StrFind.
!macro StrFindFunc FUNC LPFX
Function ${FUNC}
  Exch $R0
  Exch
  Exch $R1
  Push $R2
  Push $R3
  Push $R4
  Push $R5
  Push $R6
  Push $R7

  StrLen $R2 $R1
  StrLen $R3 $R0
  StrCpy $R7 -1

  ${If} $R3 == 0
    StrCpy $R7 0
  ${Else}
    ${If} $R2 >= $R3
      StrCpy $R4 0
      IntOp $R5 $R2 - $R3
      ${LPFX}_loop:
        StrCpy $R6 $R1 $R3 $R4
        StrCmp $R6 $R0 ${LPFX}_found
        StrCmp $R4 $R5 ${LPFX}_done
        IntOp $R4 $R4 + 1
        Goto ${LPFX}_loop
      ${LPFX}_found:
        StrCpy $R7 $R4
      ${LPFX}_done:
    ${EndIf}
  ${EndIf}

  StrCpy $R0 $R7
  Pop $R7
  Pop $R6
  Pop $R5
  Pop $R4
  Pop $R3
  Pop $R2
  Pop $R1
  Exch $R0
FunctionEnd
!macroend

!insertmacro StrFindFunc "StrFind" "StrFind"
!insertmacro StrFindFunc "un.StrFind" "UnStrFind"

; Appends $INSTDIR to HKCU\Environment\Path when it is not already present.
; The value is wrapped in ';' so a component match is exact.
Function AddToPath
  ReadRegStr $0 HKCU "Environment" "Path"
  StrCpy $1 ";$0;"
  Push $1
  Push ";$INSTDIR;"
  Call StrFind
  Pop $2

  ${If} $2 < 0
    ${If} $0 == ""
      StrCpy $0 "$INSTDIR"
    ${Else}
      StrCpy $0 "$0;$INSTDIR"
    ${EndIf}
    WriteRegExpandStr HKCU "Environment" "Path" "$0"
    SendMessage ${HWND_BROADCAST} ${WM_WININICHANGE} 0 "STR:Environment" /TIMEOUT=5000
  ${EndIf}
FunctionEnd

; Removes every ";$INSTDIR;" component from the user PATH.
Function un.RemoveFromPath
  ReadRegStr $0 HKCU "Environment" "Path"
  StrCpy $1 ";$0;"
  StrCpy $2 ";$INSTDIR;"

  UnRemoveFromPath_loop:
    Push $1
    Push $2
    Call un.StrFind
    Pop $3
    ${If} $3 >= 0
      StrCpy $4 $1 $3
      StrLen $5 $2
      IntOp $5 $3 + $5
      StrCpy $6 $1 "" $5
      StrCpy $1 "$4;$6"
      Goto UnRemoveFromPath_loop
    ${EndIf}

  StrCpy $1 $1 "" 1
  StrLen $5 $1
  ${If} $5 > 0
    IntOp $5 $5 - 1
    StrCpy $1 $1 $5
  ${EndIf}
  WriteRegExpandStr HKCU "Environment" "Path" "$1"
  SendMessage ${HWND_BROADCAST} ${WM_WININICHANGE} 0 "STR:Environment" /TIMEOUT=5000
FunctionEnd

Section "E// ${VERSION} (${ARCH})" SecMain
  SetOutPath "$INSTDIR"
  File "${SRC_DIR}/essc.exe"
  File "${SRC_DIR}/essvm.exe"
  File "${SRC_DIR}/nasm.exe"
  File "${SRC_DIR}/LICENSE"
  File "${SRC_DIR}/LICENSE.nasm"
  File "${SRC_DIR}/README.md"

  SetOutPath "$INSTDIR\docs"
  File /r "${SRC_DIR}/docs/*.*"
  SetOutPath "$INSTDIR\examples"
  File /r "${SRC_DIR}/examples/*.*"

  WriteUninstaller "$INSTDIR\Uninstall.exe"
  Call AddToPath

  WriteRegStr HKCU "${APP_KEY}" "InstallDir" "$INSTDIR"

  WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "E// ${VERSION} (${ARCH})"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "AndresDev859674"
  WriteRegStr HKCU "${UNINST_KEY}" "URLInfoAbout" "https://github.com/AndresDev859674/e-lang"
  WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\essc.exe"
  WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "EstimatedSize" 2048
SectionEnd

Section "Uninstall"
  Call un.RemoveFromPath

  Delete "$INSTDIR\essc.exe"
  Delete "$INSTDIR\essvm.exe"
  Delete "$INSTDIR\nasm.exe"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\LICENSE.nasm"
  Delete "$INSTDIR\README.md"
  RMDir /r "$INSTDIR\docs"
  RMDir /r "$INSTDIR\examples"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"

  DeleteRegKey HKCU "${APP_KEY}"
  DeleteRegKey HKCU "${UNINST_KEY}"
SectionEnd

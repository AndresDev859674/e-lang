; E// Windows installer (NSIS).
; Build from the repository root:
;   makensis -DARCH=amd64 -DOUT_FILE=/abs/path/e-lang-windows-amd64-installer.exe \
;            -DSRC_DIR=/abs/path/to/repo etc/installer_win.nsi
;
; Installs per user into %LOCALAPPDATA%\Programs\e-lang (no UAC prompt),
; optionally adds the directory to the user PATH, and registers an uninstaller.

Unicode true
XPStyle off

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

!define VERSION "0.6.0"
!define VERSION4 "0.6.0.0"
!define UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\E-lang"
!define APP_KEY "Software\e-lang"

; Matte-black and dark-gray palette: #1E1E1E / #252526 background,
; #EAEAEA text. All installer artwork lives in assets/installer/.
!define MUI_BGCOLOR "1E1E1E"
!define MUI_TEXTCOLOR "EAEAEA"
!define MUI_ICON "${SRC_DIR}/assets/installer/logo.ico"
!define MUI_UNICON "${SRC_DIR}/assets/installer/uninstall.ico"
!define MUI_WELCOMEFINISHPAGE_BITMAP "${SRC_DIR}/assets/installer/banner.bmp"
!define MUI_WELCOMEFINISHPAGE_BITMAP_NOSTRETCH
!define MUI_HEADERIMAGE
!define MUI_HEADERIMAGE_RIGHT
!define MUI_HEADERIMAGE_BITMAP "${SRC_DIR}/assets/installer/logo_header.bmp"
!define MUI_HEADERIMAGE_UNBITMAP "${SRC_DIR}/assets/installer/logo_header.bmp"

Name "E// ${VERSION} (${ARCH})"
BrandingText "E// ${VERSION}"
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
!define MUI_CUSTOMFUNCTION_GUIINIT CustomGUIInit

!define MUI_PAGE_CUSTOMFUNCTION_SHOW WelcomeShow
!insertmacro MUI_PAGE_WELCOME

!define MUI_PAGE_CUSTOMFUNCTION_SHOW LicenseShow
!insertmacro MUI_PAGE_LICENSE "${SRC_DIR}/LICENSE"

!define MUI_PAGE_CUSTOMFUNCTION_SHOW ComponentsShow
!insertmacro MUI_PAGE_COMPONENTS

!define MUI_PAGE_CUSTOMFUNCTION_SHOW DirectoryShow
!insertmacro MUI_PAGE_DIRECTORY

!define MUI_PAGE_CUSTOMFUNCTION_SHOW InstFilesShow
!insertmacro MUI_PAGE_INSTFILES

!define MUI_PAGE_CUSTOMFUNCTION_SHOW FinishShow
!insertmacro MUI_PAGE_FINISH

!define MUI_UNWELCOMEFINISHPAGE_BITMAP "${SRC_DIR}/assets/installer/uninstall_banner.bmp"
!define MUI_UNWELCOMEFINISHPAGE_BITMAP_NOSTRETCH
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

; Recolors the inner page dialog and its child controls. $HWNDPARENT is the
; outer page window inside an MUI show callback; the inner #32770 dialog owns
; the page controls.
Function CustomGUIInit
  SetCtlColors $HWNDPARENT 0xEAEAEA 0x1E1E1E
  Call SetHeaderColors
  Call StyleNavButtons
FunctionEnd

; Drops visual-style theming for the control handle in $1.
Function DisableTheme
  ${If} $1 != 0
    System::Call 'uxtheme::SetWindowTheme(p r1, w "", w "")'
  ${EndIf}
FunctionEnd

Function StyleNavButtons
  GetDlgItem $1 $HWNDPARENT 1
  Call DisableTheme
  ${If} $1 != 0
    SetCtlColors $1 0xEAEAEA 0x2A2A2A
  ${EndIf}
  GetDlgItem $1 $HWNDPARENT 2
  Call DisableTheme
  ${If} $1 != 0
    SetCtlColors $1 0xEAEAEA 0x2A2A2A
  ${EndIf}
  GetDlgItem $1 $HWNDPARENT 3
  Call DisableTheme
  ${If} $1 != 0
    SetCtlColors $1 0xEAEAEA 0x2A2A2A
  ${EndIf}
FunctionEnd

Function SetHeaderColors
  GetDlgItem $1 $HWNDPARENT 1028
  ${If} $1 != 0
    SetCtlColors $1 0x888888 0x1E1E1E
  ${EndIf}
  GetDlgItem $1 $HWNDPARENT 1256
  ${If} $1 != 0
    SetCtlColors $1 0x888888 0x1E1E1E
  ${EndIf}
  GetDlgItem $1 $HWNDPARENT 1034
  ${If} $1 != 0
    SetCtlColors $1 0x888888 0x1E1E1E
  ${EndIf}
  GetDlgItem $1 $HWNDPARENT 1046
  ${If} $1 != 0
    SetCtlColors $1 0x888888 0x1E1E1E
  ${EndIf}

  StrCpy $2 1000
  HeaderControls_loop:
    GetDlgItem $1 $HWNDPARENT $2
    StrCmp $1 0 HeaderControls_next
    SetCtlColors $1 0x888888 0x1E1E1E
  HeaderControls_next:
    IntOp $2 $2 + 1
    IntCmp $2 1300 HeaderControls_done HeaderControls_loop HeaderControls_done
  HeaderControls_done:
FunctionEnd

Function SetDarkColors
  FindWindow $0 "#32770" "" $HWNDPARENT
  ${If} $0 != 0
    SetCtlColors $0 0xEAEAEA 0x1E1E1E
  ${EndIf}
  Call SetHeaderColors
  Call StyleNavButtons
  StrCpy $2 1000
  DarkColors_loop:
    GetDlgItem $1 $0 $2
    StrCmp $1 0 DarkColors_next
    SetCtlColors $1 0xEAEAEA 0x1E1E1E
  DarkColors_next:
    IntOp $2 $2 + 1
    IntCmp $2 1200 DarkColors_done DarkColors_loop DarkColors_done
  DarkColors_done:
FunctionEnd

Function WelcomeShow
  Call SetDarkColors
FunctionEnd

Function LicenseShow
  Call SetDarkColors
  SetCtlColors $mui.LicensePage.Text 0xEAEAEA 0x1E1E1E
  SetCtlColors $mui.LicensePage.LicenseText 0xEAEAEA 0x161616
  SendMessage $mui.LicensePage.LicenseText 0x0443 0 0x161616 ; EM_SETBKGNDCOLOR (BGR)
  System::Call '*(i 92, i 0x40000000, i 0, i 0, i 0, i 0xEAEAEA, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0, i 0) p.r0'
  SendMessage $mui.LicensePage.LicenseText 0x0444 4 $0 ; EM_SETCHARFORMAT (SCF_ALL)
  System::Free $0
FunctionEnd

Function ComponentsShow
  Call SetDarkColors
  SetCtlColors $mui.ComponentsPage.Text 0xEAEAEA 0x1E1E1E
  SetCtlColors $mui.ComponentsPage.SpaceRequired 0xEAEAEA 0x1E1E1E
  GetDlgItem $1 $0 1042
  ${If} $1 != 0
    SetCtlColors $1 0xEAEAEA 0x1E1E1E
    ; BS_GROUPBOX forces black text in classic mode, so blank its caption
    ; and draw a dark STATIC label on the border instead.
    SendMessage $1 0x000C 0 "STR:" ; WM_SETTEXT
    System::Call '*(i 0, i 0, i 0, i 0) p.r2'
    System::Call 'user32::GetWindowRect(p r1, p r2)'
    System::Call '*$2(i .r3, i .r4, i .r5, i .r6)'
    System::Call 'user32::ScreenToClient(p r0, p r2)'
    System::Call '*$2(i .r3, i .r4, i .r5, i .r6)'
    IntOp $3 $3 + 8
    IntOp $4 $4 - 6
    GetDlgItem $7 $0 4242
    ${If} $7 == 0
      System::Call 'user32::CreateWindowExW(i 0, w "STATIC", w "Description", i 0x50000000, i r3, i r4, i 90, i 14, p r0, p 4242, p 0, p 0) p .r7'
    ${EndIf}
    SendMessage $1 0x0031 0 0 $8 ; WM_GETFONT
    ${If} $7 != 0
      SendMessage $7 0x0030 $8 1 ; WM_SETFONT
      SetCtlColors $7 0xEAEAEA 0x1E1E1E
    ${EndIf}
    System::Free $2
  ${EndIf}
  SendMessage $mui.ComponentsPage.Components 0x111D 0 0x1E1E1E
  SendMessage $mui.ComponentsPage.Components 0x111E 0 0xEAEAEA
FunctionEnd

Function DirectoryShow
  Call SetDarkColors
  SetCtlColors $mui.DirectoryPage.Text 0xEAEAEA 0x1E1E1E
  SetCtlColors $mui.DirectoryPage.SpaceRequired 0xEAEAEA 0x1E1E1E
  SetCtlColors $mui.DirectoryPage.SpaceAvailable 0xEAEAEA 0x1E1E1E

  StrCpy $1 $mui.DirectoryPage.DirectoryBox
  Call DisableTheme
  ${If} $1 != 0
    SetCtlColors $1 0xEAEAEA 0x1E1E1E
  ${EndIf}

  StrCpy $1 $mui.DirectoryPage.Directory
  Call DisableTheme
  ${If} $1 != 0
    SetCtlColors $1 0xEAEAEA 0x161616
  ${EndIf}

  StrCpy $1 $mui.DirectoryPage.BrowseButton
  Call DisableTheme
  ${If} $1 != 0
    SetCtlColors $1 0xEAEAEA 0x2A2A2A
  ${EndIf}
FunctionEnd

Function InstFilesShow
  Call SetDarkColors
  SetCtlColors $mui.InstFilesPage.Text 0xEAEAEA 0x1E1E1E

  StrCpy $1 $mui.InstFilesPage.Progress
  Call DisableTheme
  SendMessage $mui.InstFilesPage.Progress 0x2001 0 0x161616 ; PBM_SETBKCOLOR
  SendMessage $mui.InstFilesPage.Progress 0x0409 0 0x384AC9 ; PBM_SETBARCOLOR (coral, BGR)

  SendMessage $mui.InstFilesPage.Log 0x1001 0 0x161616 ; LVM_SETBKCOLOR
  SendMessage $mui.InstFilesPage.Log 0x1026 0 0x161616 ; LVM_SETTEXTBKCOLOR
  SendMessage $mui.InstFilesPage.Log 0x1024 0 0xEAEAEA ; LVM_SETTEXTCOLOR
FunctionEnd

Function FinishShow
  Call SetDarkColors
FunctionEnd

Section "Core Compiler & VM" SecCore
  SectionIn RO
  SetOutPath "$INSTDIR"
  File "${SRC_DIR}/essc.exe"
  File "${SRC_DIR}/essvm.exe"
  File "${SRC_DIR}/nasm.exe"
  File "${SRC_DIR}/LICENSE"
  File "${SRC_DIR}/LICENSE.nasm"
  File "${SRC_DIR}/README.md"
  SetOutPath "$INSTDIR\lib"
  File /r "${SRC_DIR}/lib/*.*"
  SetOutPath "$INSTDIR"

  WriteUninstaller "$INSTDIR\Uninstall.exe"
  WriteRegStr HKCU "${APP_KEY}" "InstallDir" "$INSTDIR"

  WriteRegStr HKCU "${UNINST_KEY}" "DisplayName" "E// ${VERSION} (${ARCH})"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayVersion" "${VERSION}"
  WriteRegStr HKCU "${UNINST_KEY}" "Publisher" "E// (e-lang) authors"
  WriteRegStr HKCU "${UNINST_KEY}" "URLInfoAbout" "https://github.com/AndresDev859674/e-lang"
  WriteRegStr HKCU "${UNINST_KEY}" "InstallLocation" "$INSTDIR"
  WriteRegStr HKCU "${UNINST_KEY}" "DisplayIcon" "$INSTDIR\essc.exe"
  WriteRegStr HKCU "${UNINST_KEY}" "UninstallString" '"$INSTDIR\Uninstall.exe"'
  WriteRegStr HKCU "${UNINST_KEY}" "QuietUninstallString" '"$INSTDIR\Uninstall.exe" /S'
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoModify" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "NoRepair" 1
  WriteRegDWORD HKCU "${UNINST_KEY}" "EstimatedSize" 2048
SectionEnd

Section "Documentation, Tools & Examples" SecDocs
  SetOutPath "$INSTDIR\docs"
  File /r "${SRC_DIR}/docs/*.*"
  SetOutPath "$INSTDIR\examples"
  File /r "${SRC_DIR}/examples/*.*"
SectionEnd

Section "Add E// to User PATH" SecPath
  Call AddToPath
SectionEnd

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecCore} "The essc compiler, the essvm bytecode VM, NASM, the lib/ standard modules, and license files."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDocs} "Language reference, examples, tools, and demo projects."
  !insertmacro MUI_DESCRIPTION_TEXT ${SecPath} "Add the install directory to your user PATH so essc and essvm work from CMD or PowerShell."
!insertmacro MUI_FUNCTION_DESCRIPTION_END

Section "Uninstall"
  Call un.RemoveFromPath

  Delete "$INSTDIR\essc.exe"
  Delete "$INSTDIR\essvm.exe"
  Delete "$INSTDIR\nasm.exe"
  Delete "$INSTDIR\LICENSE"
  Delete "$INSTDIR\LICENSE.nasm"
  Delete "$INSTDIR\README.md"
  RMDir /r "$INSTDIR\lib"
  RMDir /r "$INSTDIR\docs"
  RMDir /r "$INSTDIR\examples"
  Delete "$INSTDIR\Uninstall.exe"
  RMDir "$INSTDIR"

  DeleteRegKey HKCU "${APP_KEY}"
  DeleteRegKey HKCU "${UNINST_KEY}"
SectionEnd

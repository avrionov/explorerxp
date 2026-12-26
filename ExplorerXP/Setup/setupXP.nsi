; Modernized NSIS 3.x Installer Script for ExplorerXP
;
; Build examples:
;   makensis setupXP.nsi                          (defaults to x64, ..\..\x64\Release)
;   makensis /DARCH=x86 setupXP.nsi               (32-bit build, ..\..\Release)
;   makensis /DBIN_PATH="C:\dev\bin2" setupXP.nsi (custom binary directory)

Unicode True

;--------------------------------
; Build Configuration

!define APP_NAME         "ExplorerXP"
!ifndef APP_VERSION
  !define APP_VERSION      "1.11"
!endif
!ifndef APP_VERSION_FULL
  !define APP_VERSION_FULL "1.11.0.0"
!endif
!define APP_PUBLISHER    "Nikolay Avrionov"
!define APP_URL          "https://www.explorerxp.com"
!define APP_REG_KEY      "Software\Microsoft\Windows\CurrentVersion\Uninstall\${APP_NAME}"

!ifndef ARCH
  !define ARCH "x64"
!endif

!ifndef SOURCE_PATH
  !define SOURCE_PATH "."
!endif
!ifndef RES_PATH
  !define RES_PATH "..\res"
!endif
!ifndef BIN_PATH
  !if "${ARCH}" == "x64"
    !define BIN_PATH "..\..\x64\Release"
  !else
    !define BIN_PATH "..\..\Release"
  !endif
!endif

;--------------------------------
; Includes

!include "MUI2.nsh"
!include "x64.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"

;--------------------------------
; General Installer Settings

Name "${APP_NAME} ${APP_VERSION}"
Caption "${APP_NAME} ${APP_VERSION} Setup"
OutFile "explorerxpsetup_${APP_VERSION}_${ARCH}.exe"
BrandingText "${APP_URL}"

!if "${ARCH}" == "x64"
  InstallDir "$PROGRAMFILES64\${APP_NAME}"
!else
  InstallDir "$PROGRAMFILES\${APP_NAME}"
!endif

RequestExecutionLevel admin
ManifestDPIAware true
ManifestSupportedOS all

CRCCheck on
SetCompressor /SOLID lzma
SetDatablockOptimize on

;--------------------------------
; Modern UI 2 Configuration

!define MUI_ABORTWARNING
!define MUI_ICON "${RES_PATH}\ExplorerXP.ico"
!define MUI_UNICON "${RES_PATH}\ExplorerXP.ico"

!define MUI_FINISHPAGE_RUN "$INSTDIR\ExplorerXP.exe"
!define MUI_FINISHPAGE_RUN_TEXT "Launch ${APP_NAME}"

; Installer Pages
!insertmacro MUI_PAGE_WELCOME
!insertmacro MUI_PAGE_LICENSE "${SOURCE_PATH}\EvenSimplier.txt"
!insertmacro MUI_PAGE_COMPONENTS
!insertmacro MUI_PAGE_DIRECTORY
!insertmacro MUI_PAGE_INSTFILES
!insertmacro MUI_PAGE_FINISH

; Uninstaller Pages
!insertmacro MUI_UNPAGE_CONFIRM
!insertmacro MUI_UNPAGE_INSTFILES

; Language (must precede VIAddVersionKey /LANG=${LANG_ENGLISH})
!insertmacro MUI_LANGUAGE "English"

;--------------------------------
; Version Information

VIProductVersion "${APP_VERSION_FULL}"
VIFileVersion "${APP_VERSION_FULL}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "ProductName" "${APP_NAME}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "Comments" "ExplorerXP - Fast tabbed file explorer"
VIAddVersionKey /LANG=${LANG_ENGLISH} "CompanyName" "${APP_PUBLISHER}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "LegalCopyright" "Copyright (C) 2002 - 2026 ${APP_PUBLISHER}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "FileDescription" "${APP_NAME} Setup"
VIAddVersionKey /LANG=${LANG_ENGLISH} "FileVersion" "${APP_VERSION_FULL}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "ProductVersion" "${APP_VERSION_FULL}"
VIAddVersionKey /LANG=${LANG_ENGLISH} "InternalName" "explorerxpsetup.exe"

;--------------------------------
; Initialization Functions

Function .onInit
  UserInfo::GetAccountType
  Pop $0
  ${If} $0 != "admin"
    MessageBox MB_OK|MB_ICONSTOP "Administrator privileges are required to install ${APP_NAME}."
    Abort
  ${EndIf}

  !if "${ARCH}" == "x64"
    ${IfNot} ${RunningX64}
      MessageBox MB_OK|MB_ICONSTOP "This 64-bit installer cannot run on a 32-bit version of Windows."
      Abort
    ${EndIf}
    SetRegView 64
  !else
    SetRegView 32
  !endif

  SetShellVarContext all

  ; Preserve previous install directory on upgrades
  ReadRegStr $0 HKLM "${APP_REG_KEY}" "InstallLocation"
  ${If} $0 != ""
    StrCpy $INSTDIR $0
  ${EndIf}
FunctionEnd

Function un.onInit
  UserInfo::GetAccountType
  Pop $0
  ${If} $0 != "admin"
    MessageBox MB_OK|MB_ICONSTOP "Administrator privileges are required to uninstall ${APP_NAME}."
    Abort
  ${EndIf}

  !if "${ARCH}" == "x64"
    SetRegView 64
  !else
    SetRegView 32
  !endif

  SetShellVarContext all
FunctionEnd

;--------------------------------
; Installer Sections

Section "${APP_NAME} (required)" SecCore
  SectionIn RO

  SetOutPath "$INSTDIR"
  SetOverwrite on

  File "${BIN_PATH}\ExplorerXP.exe"
  !if /FileExists "${BIN_PATH}\DupFind.exe"
    File "${BIN_PATH}\DupFind.exe"
  !endif
  !if /FileExists "${BIN_PATH}\keyhelp.html"
    File "${BIN_PATH}\keyhelp.html"
  !endif

  WriteUninstaller "$INSTDIR\Uninst.exe"

  ; Register Add/Remove Programs entry
  WriteRegStr   HKLM "${APP_REG_KEY}" "DisplayName"          "${APP_NAME} ${APP_VERSION}"
  WriteRegStr   HKLM "${APP_REG_KEY}" "DisplayVersion"       "${APP_VERSION}"
  WriteRegStr   HKLM "${APP_REG_KEY}" "Publisher"            "${APP_PUBLISHER}"
  WriteRegStr   HKLM "${APP_REG_KEY}" "URLInfoAbout"         "${APP_URL}"
  WriteRegStr   HKLM "${APP_REG_KEY}" "DisplayIcon"          "$INSTDIR\ExplorerXP.exe,0"
  WriteRegStr   HKLM "${APP_REG_KEY}" "InstallLocation"      "$INSTDIR"
  WriteRegStr   HKLM "${APP_REG_KEY}" "UninstallString"      '"$INSTDIR\Uninst.exe"'
  WriteRegStr   HKLM "${APP_REG_KEY}" "QuietUninstallString" '"$INSTDIR\Uninst.exe" /S'
  WriteRegDWORD HKLM "${APP_REG_KEY}" "NoModify"             1
  WriteRegDWORD HKLM "${APP_REG_KEY}" "NoRepair"             1

  ${GetSize} "$INSTDIR" "/S=0K" $0 $1 $2
  IntFmt $0 "0x%08X" $0
  WriteRegDWORD HKLM "${APP_REG_KEY}" "EstimatedSize" "$0"

  ; Start Menu Shortcuts (All Users)
  RMDir /r "$SMPROGRAMS\${APP_NAME}"
  CreateDirectory "$SMPROGRAMS\${APP_NAME}"

  CreateShortCut "$SMPROGRAMS\${APP_NAME}\${APP_NAME}.lnk" "$INSTDIR\ExplorerXP.exe" "" "$INSTDIR\ExplorerXP.exe" 0
  !if /FileExists "${BIN_PATH}\DupFind.exe"
    CreateShortCut "$SMPROGRAMS\${APP_NAME}\Duplicate Find.lnk" "$INSTDIR\DupFind.exe" "" "$INSTDIR\DupFind.exe" 0
  !endif
  !if /FileExists "${BIN_PATH}\keyhelp.html"
    CreateShortCut "$SMPROGRAMS\${APP_NAME}\${APP_NAME} Help.lnk" "$INSTDIR\keyhelp.html"
  !endif
  WriteINIStr "$SMPROGRAMS\${APP_NAME}\${APP_NAME} Website.url" "InternetShortcut" "URL" "${APP_URL}"
  CreateShortCut "$SMPROGRAMS\${APP_NAME}\Uninstall ${APP_NAME}.lnk" "$INSTDIR\Uninst.exe" "" "$INSTDIR\Uninst.exe" 0
SectionEnd

Section "Explorer Context Menu" SecContextMenu
  ; Register under HKLM\Software\Classes (per-machine)
  WriteRegStr HKLM "Software\Classes\Folder\shell\ExplorerXP" "" "Open with ${APP_NAME}"
  WriteRegStr HKLM "Software\Classes\Folder\shell\ExplorerXP" "Icon" "$INSTDIR\ExplorerXP.exe,0"
  WriteRegStr HKLM "Software\Classes\Folder\shell\ExplorerXP\command" "" '"$INSTDIR\ExplorerXP.exe" "%1"'

  WriteRegStr HKLM "Software\Classes\Drive\shell\ExplorerXP" "" "Open with ${APP_NAME}"
  WriteRegStr HKLM "Software\Classes\Drive\shell\ExplorerXP" "Icon" "$INSTDIR\ExplorerXP.exe,0"
  WriteRegStr HKLM "Software\Classes\Drive\shell\ExplorerXP\command" "" '"$INSTDIR\ExplorerXP.exe" "%L"'
SectionEnd

Section "Desktop Shortcut" SecDesktop
  CreateShortCut "$DESKTOP\${APP_NAME}.lnk" "$INSTDIR\ExplorerXP.exe" "" "$INSTDIR\ExplorerXP.exe" 0
SectionEnd

;--------------------------------
; Component Descriptions

LangString DESC_SecCore        ${LANG_ENGLISH} "Core ${APP_NAME} application files and Start Menu shortcuts."
LangString DESC_SecContextMenu ${LANG_ENGLISH} "Add 'Open with ${APP_NAME}' to folder and drive context menus."
LangString DESC_SecDesktop     ${LANG_ENGLISH} "Create a shortcut to ${APP_NAME} on the Desktop."

!insertmacro MUI_FUNCTION_DESCRIPTION_BEGIN
  !insertmacro MUI_DESCRIPTION_TEXT ${SecCore}        $(DESC_SecCore)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecContextMenu} $(DESC_SecContextMenu)
  !insertmacro MUI_DESCRIPTION_TEXT ${SecDesktop}     $(DESC_SecDesktop)
!insertmacro MUI_FUNCTION_DESCRIPTION_END

;--------------------------------
; Uninstaller Section

Section "Uninstall"
  ; Remove installed files
  Delete "$INSTDIR\ExplorerXP.exe"
  Delete "$INSTDIR\DupFind.exe"
  Delete "$INSTDIR\keyhelp.html"
  Delete "$INSTDIR\Uninst.exe"

  ; Remove shortcuts
  RMDir /r "$SMPROGRAMS\${APP_NAME}"
  Delete "$DESKTOP\${APP_NAME}.lnk"

  ; Remove shell context menu entries
  DeleteRegKey HKLM "Software\Classes\Folder\shell\ExplorerXP"
  DeleteRegKey HKLM "Software\Classes\Drive\shell\ExplorerXP"

  ; Remove application and uninstall registry keys
  DeleteRegKey HKCU "Software\${APP_NAME}"
  DeleteRegKey HKLM "Software\${APP_NAME}"
  DeleteRegKey HKLM "${APP_REG_KEY}"

  ; Remove install directory if empty
  RMDir "$INSTDIR"
SectionEnd

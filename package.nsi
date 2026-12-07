; 该脚本使用 HM VNISEdit 脚本编辑器向导产生
!define LIBRARY_X64

; request admin rights for all users installation
RequestExecutionLevel admin

; 安装程序初始定义常量
!define PRODUCT_NAME "ElegooSlicer AI" ; AISlicer: own product, uninstall key and folder, next to ElegooSlicer
!define PRODUCT_PUBLISHER "Shenzhen Elegoo Technology Co.,Ltd"
;!define PRODUCT_WEB_SITE "https://www.elegoo.com"
!define PRODUCT_DIR_REGKEY "Software\Microsoft\Windows\CurrentVersion\App Paths\elegoo-ai-slicer.exe"
!define PRODUCT_UNINST_KEY "Software\Microsoft\Windows\CurrentVersion\Uninstall\${PRODUCT_NAME}"
!define PRODUCT_UNINST_ROOT_KEY "HKLM"
!define PRODUCT_STARTMENU_REGVAL "NSIS:StartMenuDir"


!define PRODUCT_UNINST_KEY_32 "Software\WOW6432Node\Microsoft\Windows\CurrentVersion\Uninstall\${PRODUCT_NAME}"

SetCompressor lzma

VIProductVersion "${PRODUCT_VERSION}"
VIAddVersionKey "ProductName" "ElegooSlicer AI"
VIAddVersionKey "FileVersion" "${PRODUCT_VERSION}"
VIAddVersionKey "ProductVersion" "${PRODUCT_VERSION}"
VIAddVersionKey "CompanyName" "Shenzhen Elegoo Technology Co., Ltd" 
VIAddVersionKey "FileDescription" "ElegooSlicer AI"
VIAddVersionKey "LegalCopyright" ""

; ------ MUI 现代界面定义 (1.67 版本以上兼容) ------
!include "MUI.nsh"
!include "nsProcess.nsh"
!include "WordFunc.nsh"
!include "FileFunc.nsh"
!include "LogicLib.nsh"
!include "nsDialogs.nsh"

; MUI 预定义常量
!define MUI_ABORTWARNING
!define MUI_ICON ".\resources\images\ElegooSlicerAI.ico" ; AISlicer: own icon (also MUI_UNICON, shortcuts)
!define MUI_UNICON ".\resources\images\ElegooSlicerAI.ico"

; 语言选择窗口常量设置
!define MUI_LANGDLL_REGISTRY_ROOT "${PRODUCT_UNINST_ROOT_KEY}"
!define MUI_LANGDLL_REGISTRY_KEY "${PRODUCT_UNINST_KEY}"
!define MUI_LANGDLL_REGISTRY_VALUENAME "NSIS:Language"

; 欢迎页面
!insertmacro MUI_PAGE_WELCOME
; 许可协议页面
!define MUI_LICENSEPAGE_CHECKBOX
!insertmacro MUI_PAGE_LICENSE ".\LICENSE.txt"
; 安装目录选择页面
!insertmacro MUI_PAGE_DIRECTORY
; AISlicer: "Connect AI apps" page (aislicer-mcp.exe --detect / --register, see docs/guide/install.md)
Page custom AIAppsPage AIAppsPageLeave
; 开始菜单设置页面
var ICONS_GROUP
;!define MUI_STARTMENUPAGE_NODISABLE
!define MUI_STARTMENUPAGE_DEFAULTFOLDER "ElegooSlicer AI"
!define MUI_STARTMENUPAGE_REGISTRY_ROOT "${PRODUCT_UNINST_ROOT_KEY}"
!define MUI_STARTMENUPAGE_REGISTRY_KEY "${PRODUCT_UNINST_KEY}"
!define MUI_STARTMENUPAGE_REGISTRY_VALUENAME "${PRODUCT_STARTMENU_REGVAL}"

; 安装界面包含的语言设置
!define LANG_ENGLISH 1033
!define LANG_CHINESE_SIMPLIFIED 2052

LangString MUI_STARTMENUPAGE_TEXT ${LANG_ENGLISH} "Do not create shortcuts"
LangString TXT_AIAPPS_TITLE ${LANG_ENGLISH} "Connect AI apps"
LangString TXT_AIAPPS_TITLE ${LANG_CHINESE_SIMPLIFIED} "连接 AI 应用"
LangString TXT_AIAPPS_SUB ${LANG_ENGLISH} "Use ElegooSlicer AI from the AI apps on this computer."
LangString TXT_AIAPPS_SUB ${LANG_CHINESE_SIMPLIFIED} "在本机的 AI 应用中使用 ElegooSlicer AI。"
LangString TXT_AIAPPS_INFO ${LANG_ENGLISH} "Adds ElegooSlicer AI to the checked AI apps as the MCP server $\"elegooslicer$\"; uninstalling removes it again. ElegooSlicer AI must be running with Preferences > General > Features > AI agent connection (MCP) on to use it."
LangString TXT_AIAPPS_INFO ${LANG_CHINESE_SIMPLIFIED} "将 ElegooSlicer AI 作为 MCP 服务器 $\"elegooslicer$\" 添加到勾选的 AI 应用；卸载时会将其移除。使用时 ElegooSlicer AI 必须正在运行，并在 偏好设置 > 常规 > 功能 中打开 AI agent connection (MCP)。"
LangString TXT_AIAPPS_NOTFOUND ${LANG_ENGLISH} "(not found)"
LangString TXT_AIAPPS_NOTFOUND ${LANG_CHINESE_SIMPLIFIED} "（未找到）"
LangString TXT_AIAPPS_DESKTOP ${LANG_ENGLISH} "Claude Desktop (opens the extension in Claude Desktop: click Install there)"
LangString TXT_AIAPPS_DESKTOP ${LANG_CHINESE_SIMPLIFIED} "Claude Desktop（在 Claude Desktop 中打开扩展：请在那里点击 Install）"
LangString MUI_STARTMENUPAGE_TEXT ${LANG_CHINESE_SIMPLIFIED} "不创建快捷方式"

!define MUI_STARTMENUPAGE_TEXT_CHECKBOX $(MUI_STARTMENUPAGE_TEXT)
!insertmacro MUI_PAGE_STARTMENU Application $ICONS_GROUP
; 安装过程页面
!insertmacro MUI_PAGE_INSTFILES
; 安装完成页面
!define MUI_FINISHPAGE_RUN "$INSTDIR\elegoo-ai-slicer.exe"
; !define MUI_FINISHPAGE_RUN
; !define MUI_FINISHPAGE_RUN_FUNCTION "RunMainApp"
!insertmacro MUI_PAGE_FINISH

; 安装卸载过程页面
!insertmacro MUI_UNPAGE_INSTFILES


!insertmacro MUI_LANGUAGE "English"
!insertmacro MUI_LANGUAGE "SimpChinese"


; 安装预释放文件
!insertmacro MUI_RESERVEFILE_LANGDLL
!insertmacro MUI_RESERVEFILE_INSTALLOPTIONS
; ------ MUI 现代界面定义结束 ------

Name "${PRODUCT_NAME} ${PRODUCT_VERSION}"
OutFile ".\build\ElegooSlicer_AI_Windows_Installer_V${PRODUCT_VERSION}.exe"
InstallDir "$PROGRAMFILES64\ElegooSlicerAI"
InstallDirRegKey HKLM "${PRODUCT_UNINST_KEY}" "UninstallString"
ShowInstDetails show
ShowUnInstDetails show

Var AIAPPS
Var AIAPPS_SEEN
Var AIAPPS_OUT
Var CB_claudecode
Var CB_codex
Var CB_antigravity
Var CB_gemini
Var CB_cursor
Var CB_vscode
Var CB_claudedesktop

; $AIAPPS = ",id,id," from the page or from /AIAPPS=id,id (silent install). Default: none.
!macro AIAPP_BOX v id label y
  ${NSD_CreateCheckbox} 0 ${y}u 100% 12u "${label}"
  Pop $CB_${v}
  ClearErrors
  ${WordFind} "$AIAPPS_OUT" "${id}$\t" "E+1{" $R0
  ${If} ${Errors}
    EnableWindow $CB_${v} 0
    ${NSD_SetText} $CB_${v} "${label} $(TXT_AIAPPS_NOTFOUND)"
  ${Else}
    ClearErrors
    ${WordFind} "$AIAPPS" ",${id}," "E+1{" $R0
    ${If} $AIAPPS_SEEN != "1"
    ${OrIfNot} ${Errors}
      ${NSD_Check} $CB_${v}
    ${EndIf}
  ${EndIf}
!macroend

!macro AIAPP_READ v id
  ${NSD_GetState} $CB_${v} $R0
  ${If} $R0 == ${BST_CHECKED}
    StrCpy $AIAPPS "$AIAPPS${id},"
  ${EndIf}
!macroend

!macro AIAPP_REGISTER id
  ClearErrors
  ${WordFind} ",$AIAPPS," ",${id}," "E+1{" $R0
  ${IfNot} ${Errors}
    nsExec::ExecToLog '"$INSTDIR\aislicer-mcp.exe" --register ${id}'
    Pop $R0
    ${If} $R0 == 0
      WriteRegDWORD ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "AIApp_${id}" 1
    ${EndIf}
  ${EndIf}
!macroend

!macro AIAPP_UNREGISTER id
  ClearErrors
  ReadRegDWORD $R0 ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "AIApp_${id}"
  ${If} $R0 == 1
    nsExec::ExecToLog '"$INSTDIR\aislicer-mcp.exe" --unregister ${id}'
    Pop $R0
  ${EndIf}
!macroend

Section "MainSection" SEC01
  ; set shell context to all users
  SetShellVarContext all

  ${WordFind} "$INSTDIR" "ElegooSlicerAI" "E+1{" $R0
  IfErrors notfound end
  notfound:
	StrCpy $INSTDIR $INSTDIR\ElegooSlicerAI	
  end:

  SetOutPath "$INSTDIR"
  SetOverwrite ifnewer
  
  File /r "${INSTALL_PATH}\*.*"
  
  ; 创建开始菜单快捷方式
  !insertmacro MUI_STARTMENU_WRITE_BEGIN Application
  CreateDirectory "$SMPROGRAMS\$ICONS_GROUP"
  CreateShortCut "$SMPROGRAMS\$ICONS_GROUP\ElegooSlicer AI.lnk" "$INSTDIR\elegoo-ai-slicer.exe" "" "$INSTDIR\resources\images\ElegooSlicerAI.ico" 0
  CreateShortCut "$DESKTOP\ElegooSlicer AI.lnk" "$INSTDIR\elegoo-ai-slicer.exe" "" "$INSTDIR\resources\images\ElegooSlicerAI.ico" 0
  !insertmacro MUI_STARTMENU_WRITE_END
SectionEnd

Section -AdditionalIcons
  !insertmacro MUI_STARTMENU_WRITE_BEGIN Application
  ;WriteIniStr "$INSTDIR\${PRODUCT_NAME}.url" "InternetShortcut" "URL" "${PRODUCT_WEB_SITE}"
  ;CreateShortCut "$SMPROGRAMS\$ICONS_GROUP\Website.lnk" "$INSTDIR\${PRODUCT_NAME}.url"
  CreateShortCut "$SMPROGRAMS\$ICONS_GROUP\Uninstall.lnk" "$INSTDIR\Uninstall.exe"
  !insertmacro MUI_STARTMENU_WRITE_END
SectionEnd

Section -Post
  WriteUninstaller "$INSTDIR\Uninstall.exe"
  ; AI apps (per-user configs: aislicer-mcp uses this process's user profile, not SetShellVarContext)
  !insertmacro AIAPP_REGISTER claude-code
  !insertmacro AIAPP_REGISTER codex
  !insertmacro AIAPP_REGISTER antigravity
  !insertmacro AIAPP_REGISTER gemini
  !insertmacro AIAPP_REGISTER cursor
  !insertmacro AIAPP_REGISTER vscode
  !insertmacro AIAPP_REGISTER claude-desktop
  WriteRegStr HKLM "${PRODUCT_DIR_REGKEY}" "" "$INSTDIR\elegoo-ai-slicer.exe"
  WriteRegStr ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "DisplayName" "$(^Name)"
  WriteRegStr ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "UninstallString" "$INSTDIR\Uninstall.exe"
  WriteRegStr ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "DisplayIcon" "$INSTDIR\elegoo-ai-slicer.exe"
  WriteRegStr ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "DisplayVersion" "${PRODUCT_VERSION}"
  ;WriteRegStr ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "URLInfoAbout" "${PRODUCT_WEB_SITE}"
  WriteRegStr ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "Publisher" "${PRODUCT_PUBLISHER}"
SectionEnd


#-- 根据 NSIS 脚本编辑规则，所有 Function 区段必须放置在 Section 区段之后编写，以避免安装程序出现未可预知的问题。--#
Var UNINSTALL_PROG
Var OLD_VER
Var UNINSTALL_PROG_32
Var OLD_VER_32
Var PUBLIC_DESKTOP_PATH
Var OLD_PATH
Var VER_INFO
Var UNINSTALL_PATH
Function AIAppsPage
  !insertmacro MUI_HEADER_TEXT "$(TXT_AIAPPS_TITLE)" "$(TXT_AIAPPS_SUB)"
  InitPluginsDir
  ; The program is not installed yet: run a copy from the plugins folder (read only: --detect).
  File "/oname=$PLUGINSDIR\aislicer-mcp.exe" "${INSTALL_PATH}\aislicer-mcp.exe"
  nsExec::ExecToStack '"$PLUGINSDIR\aislicer-mcp.exe" --detect'
  Pop $R1
  Pop $AIAPPS_OUT
  nsDialogs::Create 1018
  Pop $R0
  ${If} $R0 == error
    Abort
  ${EndIf}
  ${NSD_CreateLabel} 0 0 100% 36u "$(TXT_AIAPPS_INFO)"
  Pop $R0
  ${If} $R1 != 0
    ; exit 3: the installer runs as another user than the one signed in (message in the output)
    ${NSD_CreateLabel} 0 44u 100% 60u "$AIAPPS_OUT"
    Pop $R0
    StrCpy $AIAPPS ""
    StrCpy $AIAPPS_OUT ""
    nsDialogs::Show
    Return
  ${EndIf}
  !insertmacro AIAPP_BOX claudecode claude-code "Claude Code" 42
  !insertmacro AIAPP_BOX codex codex "Codex (CLI, IDE extension, app)" 56
  !insertmacro AIAPP_BOX antigravity antigravity "Antigravity" 70
  !insertmacro AIAPP_BOX gemini gemini "Gemini CLI" 84
  !insertmacro AIAPP_BOX cursor cursor "Cursor" 98
  !insertmacro AIAPP_BOX vscode vscode "VS Code" 112
  !insertmacro AIAPP_BOX claudedesktop claude-desktop "$(TXT_AIAPPS_DESKTOP)" 126
  nsDialogs::Show
FunctionEnd

Function AIAppsPageLeave
  StrCpy $AIAPPS_SEEN "1"
  StrCpy $AIAPPS ","
  ${If} $AIAPPS_OUT == ""
    Return
  ${EndIf}
  !insertmacro AIAPP_READ claudecode claude-code
  !insertmacro AIAPP_READ codex codex
  !insertmacro AIAPP_READ antigravity antigravity
  !insertmacro AIAPP_READ gemini gemini
  !insertmacro AIAPP_READ cursor cursor
  !insertmacro AIAPP_READ vscode vscode
  !insertmacro AIAPP_READ claudedesktop claude-desktop
FunctionEnd

; 定义语言字符串
LangString TXT_UNINSTALL_SUCCESS ${LANG_ENGLISH} "$(^Name) has been successfully removed from your computer."
LangString TXT_UNINSTALL_SUCCESS ${LANG_CHINESE_SIMPLIFIED} "$(^Name) 已成功从您的计算机中删除。"


Function UninstallOldVersion
  ; 执行卸载 	
  Exch $0 
  ${If} $0 != ""
    ${WordReplace} "$0" "$\"" "" "+" $0
    StrCpy $UNINSTALL_PATH $0
	StrCpy $OLD_PATH $0 -13	
	ExecWait '"$UNINSTALL_PATH" /S _?=$OLD_PATH' $0
	DetailPrint "Uninstall.exe returned $0"
	Delete "$UNINSTALL_PATH"
	RMDir /r $OLD_PATH
	;旧版本桌面快捷方式放在了public下 默认的卸载程序无法删除掉
	ReadRegStr $PUBLIC_DESKTOP_PATH HKLM "Software\Microsoft\Windows\CurrentVersion\Explorer\Shell Folders" "Common Desktop"
    Delete "$PUBLIC_DESKTOP_PATH\ElegooSlicer AI.lnk"
  ${EndIf}
FunctionEnd


Function .onInit
  ; set shell context to all users
  SetShellVarContext all
  SetRegView 64
  ; /AIAPPS=claude-code,codex,... : AI apps to connect (silent installs connect none without it)
  ${GetParameters} $R0
  ClearErrors
  ${GetOptions} $R0 "/AIAPPS=" $AIAPPS
  ${If} ${Errors}
    StrCpy $AIAPPS ""
  ${EndIf}
  ;!insertmacro MUI_LANGDLL_DISPLAY 
  System::Call 'Kernel32::GetUserDefaultUILanguage() i.r0'
  ${If} $0 == ${LANG_CHINESE_SIMPLIFIED}
      StrCpy $LANGUAGE ${LANG_CHINESE_SIMPLIFIED}
  ${Else}
      StrCpy $LANGUAGE ${LANG_ENGLISH}
  ${EndIf}

  ReadRegStr $UNINSTALL_PROG ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "UninstallString"
  ReadRegStr $OLD_VER ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}" "DisplayVersion"
  ReadRegStr $UNINSTALL_PROG_32 ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY_32}" "UninstallString"
  ReadRegStr $OLD_VER_32 ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY_32}" "DisplayVersion"    

  nsProcess::_FindProcess "elegoo-ai-slicer.exe"
  Pop $R0 
  ${If} $R0 == 0
    ;在安装和卸载的初始化中LangString还未根据语言类型加载，动态判断处理
	${If} $LANGUAGE == ${LANG_ENGLISH}
	  MessageBox MB_OKCANCEL|MB_ICONSTOP "The installer has detected that ${PRODUCT_NAME} is running.$\nClick 'OK' to force close ${PRODUCT_NAME} and continue the installation.Click 'Cancel' to exit the installer." /SD IDOK IDOK kill_and_continue IDCANCEL abort_install
	${Else}
	  MessageBox MB_OKCANCEL|MB_ICONSTOP "安装程序检测到 ${PRODUCT_NAME} 正在运行。是否要强制关闭它并继续安装?$\n点击 '确认' 强制关闭并继续安装，点击 '取消' 退出安装程序。" /SD IDOK IDOK kill_and_continue IDCANCEL abort_install
	${EndIf} 
  ${EndIf} 
  
  StrCpy $VER_INFO ""
  
  ${If} $UNINSTALL_PROG != ""
    StrCpy $VER_INFO $OLD_VER
  ${ElseIf} $UNINSTALL_PROG_32 != ""	
	StrCpy $VER_INFO $OLD_VER_32
  ${Else}
    goto done
  ${EndIf} 
   	
  ${If} $LANGUAGE == ${LANG_ENGLISH}
	MessageBox MB_YESNO|MB_ICONQUESTION "Detected version $VER_INFO. Do you want to uninstall it and continue with the installation?" /SD IDYES IDYES uninstall_old_version IDNO abort_install
  ${Else}
    MessageBox MB_YESNO|MB_ICONQUESTION "检测到版本 $VER_INFO。是否要卸载它并继续安装?" /SD IDYES IDYES uninstall_old_version IDNO abort_install
  ${EndIf}
  
  abort_install:
    Abort
	
  kill_and_continue:
    nsProcess::_KillProcess "elegoo-ai-slicer.exe"
    Pop $R0
	Sleep 1000 
	goto uninstall_old_version 
	
  uninstall_old_version:  
    Push $UNINSTALL_PROG
    Call UninstallOldVersion
	Push $UNINSTALL_PROG_32
    Call UninstallOldVersion 
	${If} $OLD_PATH != ""
	  StrCpy $INSTDIR $OLD_PATH
	${EndIf}
	
  done:
	
FunctionEnd

Function RunMainApp
 ; 使用 System::Call 以普通权限运行程序
  System::Call 'shell32::ShellExecute(i 0, t"open", t"explorer.exe", t" /e,elegoo-ai-slicer.exe", t"$INSTDIR\\", i 0)'
FunctionEnd

/******************************
 *  以下是安装程序的卸载部分  *
 ******************************/

Section Uninstall
  ; set shell context to all users for uninstallation
  SetShellVarContext all
  SetRegView 64
  !insertmacro MUI_STARTMENU_GETFOLDER "Application" $ICONS_GROUP
  Delete "$SMPROGRAMS\$ICONS_GROUP\Uninstall.lnk"
  Delete "$SMPROGRAMS\$ICONS_GROUP\Website.lnk"
  Delete "$DESKTOP\ElegooSlicer AI.lnk"
  Delete "$SMPROGRAMS\$ICONS_GROUP\ElegooSlicer AI.lnk"
  RMDir "$SMPROGRAMS\$ICONS_GROUP"

  ; AI apps connected by the installer: take our entry out again (before the program is deleted)
  !insertmacro AIAPP_UNREGISTER claude-code
  !insertmacro AIAPP_UNREGISTER codex
  !insertmacro AIAPP_UNREGISTER antigravity
  !insertmacro AIAPP_UNREGISTER gemini
  !insertmacro AIAPP_UNREGISTER cursor
  !insertmacro AIAPP_UNREGISTER vscode
  !insertmacro AIAPP_UNREGISTER claude-desktop

  RMDir /r "$INSTDIR"

  DeleteRegKey ${PRODUCT_UNINST_ROOT_KEY} "${PRODUCT_UNINST_KEY}"
  DeleteRegKey HKLM "${PRODUCT_DIR_REGKEY}"
  SetAutoClose true
  
SectionEnd

#-- 根据 NSIS 脚本编辑规则，所有 Function 区段必须放置在 Section 区段之后编写，以避免安装程序出现未可预知的问题。--#

Function un.onInit
  ; set shell context to all users for uninstallation
  SetShellVarContext all
  System::Call 'Kernel32::GetUserDefaultUILanguage() i.r0'
  ${If} $0 == ${LANG_CHINESE_SIMPLIFIED}
      StrCpy $LANGUAGE ${LANG_CHINESE_SIMPLIFIED}
  ${Else}
      StrCpy $LANGUAGE ${LANG_ENGLISH}
  ${EndIf}
  ;!insertmacro MUI_UNGETLANGUAGE
  ;在un.onInit 中只能调用un函数，在onInit中无法调用un，所以检测正在进行的检测 各自实现
  nsProcess::_FindProcess "elegoo-ai-slicer.exe"
  Pop $R0
  ${If} $R0 = 0
  	${If} $LANGUAGE == ${LANG_ENGLISH}
	  MessageBox MB_OKCANCEL|MB_ICONSTOP "The installer has detected that ${PRODUCT_NAME} is running.$\nClick 'OK' to force close ${PRODUCT_NAME} and continue the installation.$\nClick 'Cancel' to exit the installer." /SD IDOK IDOK kill_and_continue IDCANCEL abort_install
	${Else}
	  MessageBox MB_OKCANCEL|MB_ICONSTOP "安装程序检测到 ${PRODUCT_NAME} 正在运行。是否要强制关闭它并继续安装?$\n点击 '确认' 强制关闭并继续安装，点击 '取消' 退出安装程序。" /SD IDOK IDOK kill_and_continue IDCANCEL abort_install
	${EndIf} 
  ${EndIf} 
  Goto done 

  abort_install:
    Abort 

  kill_and_continue:
    nsProcess::_KillProcess "elegoo-ai-slicer.exe"
    Pop $R0
    Sleep 1000 

  done:
	${If} $LANGUAGE == ${LANG_ENGLISH}
	  MessageBox MB_ICONQUESTION|MB_YESNO|MB_DEFBUTTON2 "Do you really want to completely remove $(^Name)?" /SD IDYES IDYES continue_uninstall IDNO abort_uninstall
	${Else}
	  MessageBox MB_ICONQUESTION|MB_YESNO|MB_DEFBUTTON2 "您确定要完全卸载 $(^Name) 吗？" /SD IDYES IDYES continue_uninstall IDNO abort_uninstall
	${EndIf} 


  abort_uninstall:
    Abort
  
  continue_uninstall:
   
FunctionEnd


Function un.onUninstSuccess
  HideWindow
  MessageBox MB_ICONINFORMATION|MB_OK $(TXT_UNINSTALL_SUCCESS) /SD IDOK
FunctionEnd


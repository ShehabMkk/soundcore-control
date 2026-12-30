; Optional LDAC A2DP Kernel Driver installation prompt during Soundcore Control Setup

!macro NSIS_HOOK_POSTINSTALL
  MessageBox MB_YESNO|MB_ICONQUESTION \
    "Soundcore Control is installed!$\r$\n$\r$\nWould you like to also install the optional Windows LDAC A2DP Kernel Driver (l4nc_a2dp.sys)?$\r$\n$\r$\n(Requires Administrator permission and Windows Test Signing Mode. You can also install or remove it anytime from Settings.)" \
    IDNO skip_ldac_driver

  ExecShell "runas" "powershell.exe" '-NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\resources\driver\install_ldac_driver.ps1" -Action Install'

  skip_ldac_driver:
!macroend

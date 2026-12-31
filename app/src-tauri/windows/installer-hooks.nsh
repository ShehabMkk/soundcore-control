; Stop any running LDAC dongle bridge before overwriting files during upgrade
!macro NSIS_HOOK_PREINSTALL
  nsExec::ExecToLog 'taskkill /F /IM soundcore-ldac-bridge.exe'
!macroend

; Sleek LDAC method chooser during Soundcore Control Setup

!macro NSIS_HOOK_POSTINSTALL
  MessageBox MB_YESNOCANCEL|MB_ICONQUESTION \
    "Soundcore Control is installed!$\r$\n$\r$\nChoose how you want to enable LDAC Hi-Res audio on Windows:$\r$\n$\r$\n  [YES]  Use USB Bluetooth Dongle  (Recommended · Secure Boot stays ON)$\r$\n             Automatically binds your external USB dongle to Microsoft WinUSB.$\r$\n$\r$\n  [NO]   Use Internal Bluetooth Kernel Driver  (Requires Secure Boot OFF)$\r$\n             Installs l4nc_a2dp.sys on your laptop's built-in Bluetooth.$\r$\n$\r$\n  [CANCEL]  Skip for now  (Set up anytime later in Settings)" \
    IDYES setup_usb_dongle IDNO setup_kernel_driver
  Goto done_ldac_setup

  setup_usb_dongle:
    ExecShell "runas" "powershell.exe" '-NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\winusb\setup_usb_dongle.ps1" -Action Install'
    Goto done_ldac_setup

  setup_kernel_driver:
    ExecShell "runas" "powershell.exe" '-NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\driver\install_ldac_driver.ps1" -Action Install'
    Goto done_ldac_setup

  done_ldac_setup:
!macroend

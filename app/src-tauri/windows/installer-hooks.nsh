; Optional LDAC A2DP setup prompt during Soundcore Control Setup

!macro NSIS_HOOK_POSTINSTALL
  MessageBox MB_YESNO|MB_ICONQUESTION \
    "Soundcore Control is installed!$\r$\n$\r$\nLDAC on Windows works in TWO ways:$\r$\n  1) USB Bluetooth Dongle (Recommended - works with Secure Boot ON):$\r$\n     Bind a USB Bluetooth dongle to WinUSB via Zadig, then start the built-in LDAC Bridge in Settings.$\r$\n$\r$\n  2) Internal Laptop Bluetooth Kernel Driver (l4nc_a2dp.sys):$\r$\n     Requires Administrator permission and disabling Secure Boot (Test Signing Mode).$\r$\n$\r$\nWould you like to install Option 2 (the internal Bluetooth Kernel Driver) right now?$\r$\n(Click No if you plan to use a USB Dongle or keep Secure Boot enabled.)" \
    IDNO skip_ldac_driver

  ExecShell "runas" "powershell.exe" '-NoProfile -ExecutionPolicy Bypass -File "$INSTDIR\resources\driver\install_ldac_driver.ps1" -Action Install'

  skip_ldac_driver:
!macroend

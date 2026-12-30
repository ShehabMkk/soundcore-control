---
name: New Earbud Model Support
about: Request or contribute support for another Soundcore / Bluetooth earbud model
title: "[Device] Add support for <Model Name>"
labels: enhancement, device-support
---

## Device Details
- **Brand & Model Name:** (e.g., soundcore Liberty 4 Pro / Space Q45 / P40i)
- **Model Number:** (e.g., A3954)
- **Firmware Version:** 

## Windows Bluetooth Info (Optional)
Run this in PowerShell while paired and paste the output:
```powershell
Get-PnpDevice | Where-Object { $_.InstanceId -match "BTHENUM" } | Format-Table FriendlyName, InstanceId -AutoSize
```

## Features Supported by This Model
- [ ] ANC / Transparency / Normal
- [ ] Game Mode (Low Latency)
- [ ] LDAC
- [ ] 8-Band Custom EQ / Presets
- [ ] Touch Controls Customization
- [ ] 3D Surround Sound

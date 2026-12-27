@ stub DeviceInternetSettingUiW
@ stdcall DiInstallDevice(ptr ptr ptr ptr long ptr)
@ stdcall DiInstallDriverA(ptr str long ptr)
@ stdcall DiInstallDriverW(ptr wstr long ptr)
@ stdcall DiUninstallDriverA(ptr str long ptr)
@ stdcall DiUninstallDriverW(ptr wstr long ptr)
@ stdcall DiRollbackDriver(ptr ptr ptr long ptr)
@ stub DiShowUpdateDevice
@ stdcall DiUninstallDevice(ptr ptr ptr long ptr)
@ stdcall InstallNewDevice(long ptr ptr)
@ stdcall InstallSelectedDriver(long ptr wstr long ptr)
@ stub InstallWindowsUpdateDriver
@ stub SetInternetPolicies
@ stdcall UpdateDriverForPlugAndPlayDevicesA(long str str long ptr)
@ stdcall UpdateDriverForPlugAndPlayDevicesW(long wstr wstr long ptr)
@ stub pDiDeviceInstallActionW
@ stub pDiDeviceInstallNotificationW
@ stub pDiDoDeviceInstallAsAdmin
@ stub pDiDoFinishInstallAsAdmin
@ stub pDiDoNullDriverInstall

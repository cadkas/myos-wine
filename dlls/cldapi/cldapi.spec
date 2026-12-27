@ stub CfAbortOperation
@ stub CfCloseAppPolicy
@ stdcall CfCloseHandle(ptr)
@ stdcall CfConnectSyncRoot(wstr ptr ptr long ptr)
@ stdcall CfConvertToPlaceholder(ptr ptr long long ptr ptr)
@ stdcall CfCreatePlaceholders(wstr ptr long long ptr)
@ stdcall CfDehydratePlaceholder(ptr int64 int64 long ptr)
@ stub CfDehydratePlaceholderEx
@ stdcall CfDisconnectSyncRoot(int64)
@ stub CfEnumAppPolicy
@ stdcall CfExecute(ptr ptr)
@ stdcall CfGetCorrelationVector(ptr ptr)
@ stub CfGetLastSyncStatus
@ stdcall CfGetPlaceholderInfo(ptr long ptr long ptr)
@ stdcall CfGetPlaceholderRangeInfo(ptr long int64 int64 ptr long ptr)
@ stdcall CfGetPlaceholderRangeInfoForHydration(int64 int64 int64 long int64 int64 ptr long ptr)
@ stdcall CfGetPlaceholderStateFromAttributeTag(long long)
@ stdcall CfGetPlaceholderStateFromFileInfo(ptr long)
@ stdcall CfGetPlaceholderStateFromFindData(ptr)
@ stdcall CfGetPlatformInfo(ptr)
@ stdcall CfGetSyncRootInfoByHandle(ptr long ptr long ptr)
@ stdcall CfGetSyncRootInfoByPath(wstr long ptr long ptr)
@ stdcall CfGetTransferKey(ptr ptr)
@ stdcall CfGetWin32HandleFromProtectedHandle(ptr)
@ stdcall CfHydratePlaceholder(ptr int64 int64 long ptr)
@ stub CfHydratePlaceholderWithAttributionPrivate
@ stub CfLockProperties
@ stub CfOpenAppPolicy
@ stdcall CfOpenFileWithOplock(wstr long ptr)
@ stub CfOpenProgressEvent
@ stub CfQueryProgress
@ stdcall CfQuerySyncProviderStatus(int64 ptr)
@ stdcall CfReferenceProtectedHandle(ptr)
@ stdcall CfRegisterSyncRoot(wstr ptr ptr long)
@ stdcall CfReleaseProtectedHandle(ptr)
@ stdcall CfReleaseTransferKey(ptr ptr)
@ stdcall CfReportProviderProgress(int64 int64 int64 int64)
@ stdcall CfReportProviderProgress2(int64 int64 int64 int64 int64 long)
@ stdcall CfReportSyncStatus(wstr ptr)
@ stub CfRetrieveProperties
@ stdcall CfRevertPlaceholder(ptr long ptr)
@ stub CfSetAppPolicy
@ stdcall CfSetCorrelationVector(ptr ptr)
@ stdcall CfSetInSyncState(ptr long long ptr)
@ stdcall CfSetPinState(ptr long long ptr)
@ stub CfStoreProperties
@ stub CfTestToggleSyncMsgThreadWaitEvent
@ stub CfUnlockProperties
@ stdcall CfUnregisterSyncRoot(wstr)
@ stdcall CfUpdatePlaceholder(ptr ptr ptr long ptr long long ptr ptr)
@ stdcall CfUpdateSyncProviderStatus(int64 long)

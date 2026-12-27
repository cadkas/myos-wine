/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_zw_aliases.S — Zw* -> Nt* forwarding thunks
 *
 * Every Zw* function is identical to its Nt* counterpart.
 * Each thunk is a single B instruction (AArch64) — zero overhead.
 * Auto-generated from Wine ntdll.spec — do not edit manually.
 */

.text

.global ZwAcceptConnectPort
ZwAcceptConnectPort:
    b NtAcceptConnectPort

.global ZwAccessCheck
ZwAccessCheck:
    b NtAccessCheck

.global ZwAccessCheckAndAuditAlarm
ZwAccessCheckAndAuditAlarm:
    b NtAccessCheckAndAuditAlarm

.global ZwAccessCheckByTypeAndAuditAlarm
ZwAccessCheckByTypeAndAuditAlarm:
    b NtAccessCheckByTypeAndAuditAlarm

.global ZwAddAtom
ZwAddAtom:
    b NtAddAtom

.global ZwAdjustGroupsToken
ZwAdjustGroupsToken:
    b NtAdjustGroupsToken

.global ZwAdjustPrivilegesToken
ZwAdjustPrivilegesToken:
    b NtAdjustPrivilegesToken

.global ZwAlertMultipleThreadByThreadId
ZwAlertMultipleThreadByThreadId:
    b NtAlertMultipleThreadByThreadId

.global ZwAlertResumeThread
ZwAlertResumeThread:
    b NtAlertResumeThread

.global ZwAlertThread
ZwAlertThread:
    b NtAlertThread

.global ZwAlertThreadByThreadId
ZwAlertThreadByThreadId:
    b NtAlertThreadByThreadId

.global ZwAllocateLocallyUniqueId
ZwAllocateLocallyUniqueId:
    b NtAllocateLocallyUniqueId

.global ZwAllocateReserveObject
ZwAllocateReserveObject:
    b NtAllocateReserveObject

.global ZwAllocateUuids
ZwAllocateUuids:
    b NtAllocateUuids

.global ZwAllocateVirtualMemory
ZwAllocateVirtualMemory:
    b NtAllocateVirtualMemory

.global ZwAllocateVirtualMemoryEx
ZwAllocateVirtualMemoryEx:
    b NtAllocateVirtualMemoryEx

.global ZwApphelpCacheControl
ZwApphelpCacheControl:
    b NtApphelpCacheControl

.global ZwAreMappedFilesTheSame
ZwAreMappedFilesTheSame:
    b NtAreMappedFilesTheSame

.global ZwAssignProcessToJobObject
ZwAssignProcessToJobObject:
    b NtAssignProcessToJobObject

.global ZwAssociateWaitCompletionPacket
ZwAssociateWaitCompletionPacket:
    b NtAssociateWaitCompletionPacket

.global ZwCallbackReturn
ZwCallbackReturn:
    b NtCallbackReturn

.global ZwCancelIoFile
ZwCancelIoFile:
    b NtCancelIoFile

.global ZwCancelIoFileEx
ZwCancelIoFileEx:
    b NtCancelIoFileEx

.global ZwCancelWaitCompletionPacket
ZwCancelWaitCompletionPacket:
    b NtCancelWaitCompletionPacket

.global ZwCancelSynchronousIoFile
ZwCancelSynchronousIoFile:
    b NtCancelSynchronousIoFile

.global ZwCancelTimer
ZwCancelTimer:
    b NtCancelTimer

.global ZwClearEvent
ZwClearEvent:
    b NtClearEvent

.global ZwClose
ZwClose:
    b NtClose

.global ZwCloseObjectAuditAlarm
ZwCloseObjectAuditAlarm:
    b NtCloseObjectAuditAlarm

.global ZwCommitTransaction
ZwCommitTransaction:
    b NtCommitTransaction

.global ZwCompareObjects
ZwCompareObjects:
    b NtCompareObjects

.global ZwCompareTokens
ZwCompareTokens:
    b NtCompareTokens

.global ZwCompleteConnectPort
ZwCompleteConnectPort:
    b NtCompleteConnectPort

.global ZwConnectPort
ZwConnectPort:
    b NtConnectPort

.global ZwContinue
ZwContinue:
    b NtContinue

.global ZwContinueEx
ZwContinueEx:
    b NtContinueEx

.global ZwConvertBetweenAuxiliaryCounterAndPerformanceCounter
ZwConvertBetweenAuxiliaryCounterAndPerformanceCounter:
    b NtConvertBetweenAuxiliaryCounterAndPerformanceCounter

.global ZwCreateDebugObject
ZwCreateDebugObject:
    b NtCreateDebugObject

.global ZwCreateDirectoryObject
ZwCreateDirectoryObject:
    b NtCreateDirectoryObject

.global ZwCreateEvent
ZwCreateEvent:
    b NtCreateEvent

.global ZwCreateFile
ZwCreateFile:
    b NtCreateFile

.global ZwCreateIoCompletion
ZwCreateIoCompletion:
    b NtCreateIoCompletion

.global ZwCreateWaitCompletionPacket
ZwCreateWaitCompletionPacket:
    b NtCreateWaitCompletionPacket

.global ZwCreateJobObject
ZwCreateJobObject:
    b NtCreateJobObject

.global ZwCreateKey
ZwCreateKey:
    b NtCreateKey

.global ZwCreateKeyTransacted
ZwCreateKeyTransacted:
    b NtCreateKeyTransacted

.global ZwCreateKeyedEvent
ZwCreateKeyedEvent:
    b NtCreateKeyedEvent

.global ZwCreateLowBoxToken
ZwCreateLowBoxToken:
    b NtCreateLowBoxToken

.global ZwCreateMailslotFile
ZwCreateMailslotFile:
    b NtCreateMailslotFile

.global ZwCreateMutant
ZwCreateMutant:
    b NtCreateMutant

.global ZwCreateNamedPipeFile
ZwCreateNamedPipeFile:
    b NtCreateNamedPipeFile

.global ZwCreatePagingFile
ZwCreatePagingFile:
    b NtCreatePagingFile

.global ZwCreatePort
ZwCreatePort:
    b NtCreatePort

.global ZwCreateProcessEx
ZwCreateProcessEx:
    b NtCreateProcessEx

.global ZwCreateSection
ZwCreateSection:
    b NtCreateSection

.global ZwCreateSectionEx
ZwCreateSectionEx:
    b NtCreateSectionEx

.global ZwCreateSemaphore
ZwCreateSemaphore:
    b NtCreateSemaphore

.global ZwCreateSymbolicLinkObject
ZwCreateSymbolicLinkObject:
    b NtCreateSymbolicLinkObject

.global ZwCreateThread
ZwCreateThread:
    b NtCreateThread

.global ZwCreateThreadEx
ZwCreateThreadEx:
    b NtCreateThreadEx

.global ZwCreateTimer
ZwCreateTimer:
    b NtCreateTimer

.global ZwCreateToken
ZwCreateToken:
    b NtCreateToken

.global ZwCreateTransaction
ZwCreateTransaction:
    b NtCreateTransaction

.global ZwCreateUserProcess
ZwCreateUserProcess:
    b NtCreateUserProcess

.global ZwDebugActiveProcess
ZwDebugActiveProcess:
    b NtDebugActiveProcess

.global ZwDebugContinue
ZwDebugContinue:
    b NtDebugContinue

.global ZwDelayExecution
ZwDelayExecution:
    b NtDelayExecution

.global ZwDeleteAtom
ZwDeleteAtom:
    b NtDeleteAtom

.global ZwDeleteFile
ZwDeleteFile:
    b NtDeleteFile

.global ZwDeleteKey
ZwDeleteKey:
    b NtDeleteKey

.global ZwDeleteValueKey
ZwDeleteValueKey:
    b NtDeleteValueKey

.global ZwDeviceIoControlFile
ZwDeviceIoControlFile:
    b NtDeviceIoControlFile

.global ZwDisplayString
ZwDisplayString:
    b NtDisplayString

.global ZwDuplicateObject
ZwDuplicateObject:
    b NtDuplicateObject

.global ZwDuplicateToken
ZwDuplicateToken:
    b NtDuplicateToken

.global ZwEnumerateKey
ZwEnumerateKey:
    b NtEnumerateKey

.global ZwEnumerateValueKey
ZwEnumerateValueKey:
    b NtEnumerateValueKey

.global ZwFilterToken
ZwFilterToken:
    b NtFilterToken

.global ZwFindAtom
ZwFindAtom:
    b NtFindAtom

.global ZwFlushBuffersFile
ZwFlushBuffersFile:
    b NtFlushBuffersFile

.global ZwFlushBuffersFileEx
ZwFlushBuffersFileEx:
    b NtFlushBuffersFileEx

.global ZwFlushInstructionCache
ZwFlushInstructionCache:
    b NtFlushInstructionCache

.global ZwFlushKey
ZwFlushKey:
    b NtFlushKey

.global ZwFlushProcessWriteBuffers
ZwFlushProcessWriteBuffers:
    b NtFlushProcessWriteBuffers

.global ZwFlushVirtualMemory
ZwFlushVirtualMemory:
    b NtFlushVirtualMemory

.global ZwFreeVirtualMemory
ZwFreeVirtualMemory:
    b NtFreeVirtualMemory

.global ZwFsControlFile
ZwFsControlFile:
    b NtFsControlFile

.global ZwGetCurrentProcessorNumber
ZwGetCurrentProcessorNumber:
    b NtGetCurrentProcessorNumber

.global ZwGetNextProcess
ZwGetNextProcess:
    b NtGetNextProcess

.global ZwGetNextThread
ZwGetNextThread:
    b NtGetNextThread

.global ZwGetNlsSectionPtr
ZwGetNlsSectionPtr:
    b NtGetNlsSectionPtr

.global ZwGetWriteWatch
ZwGetWriteWatch:
    b NtGetWriteWatch

.global ZwImpersonateAnonymousToken
ZwImpersonateAnonymousToken:
    b NtImpersonateAnonymousToken

.global ZwImpersonateClientOfPort
ZwImpersonateClientOfPort:
    b NtImpersonateClientOfPort

.global ZwInitializeNlsFiles
ZwInitializeNlsFiles:
    b NtInitializeNlsFiles

.global ZwInitiatePowerAction
ZwInitiatePowerAction:
    b NtInitiatePowerAction

.global ZwIsProcessInJob
ZwIsProcessInJob:
    b NtIsProcessInJob

.global ZwListenPort
ZwListenPort:
    b NtListenPort

.global ZwLoadDriver
ZwLoadDriver:
    b NtLoadDriver

.global ZwLoadKey
ZwLoadKey:
    b NtLoadKey

.global ZwLoadKey2
ZwLoadKey2:
    b NtLoadKey2

.global ZwLoadKeyEx
ZwLoadKeyEx:
    b NtLoadKeyEx

.global ZwLockFile
ZwLockFile:
    b NtLockFile

.global ZwLockVirtualMemory
ZwLockVirtualMemory:
    b NtLockVirtualMemory

.global ZwMakePermanentObject
ZwMakePermanentObject:
    b NtMakePermanentObject

.global ZwMakeTemporaryObject
ZwMakeTemporaryObject:
    b NtMakeTemporaryObject

.global ZwMapUserPhysicalPagesScatter
ZwMapUserPhysicalPagesScatter:
    b NtMapUserPhysicalPagesScatter

.global ZwMapViewOfSection
ZwMapViewOfSection:
    b NtMapViewOfSection

.global ZwMapViewOfSectionEx
ZwMapViewOfSectionEx:
    b NtMapViewOfSectionEx

.global ZwNotifyChangeDirectoryFile
ZwNotifyChangeDirectoryFile:
    b NtNotifyChangeDirectoryFile

.global ZwNotifyChangeKey
ZwNotifyChangeKey:
    b NtNotifyChangeKey

.global ZwNotifyChangeMultipleKeys
ZwNotifyChangeMultipleKeys:
    b NtNotifyChangeMultipleKeys

.global ZwOpenDirectoryObject
ZwOpenDirectoryObject:
    b NtOpenDirectoryObject

.global ZwOpenEvent
ZwOpenEvent:
    b NtOpenEvent

.global ZwOpenFile
ZwOpenFile:
    b NtOpenFile

.global ZwOpenIoCompletion
ZwOpenIoCompletion:
    b NtOpenIoCompletion

.global ZwOpenJobObject
ZwOpenJobObject:
    b NtOpenJobObject

.global ZwOpenKey
ZwOpenKey:
    b NtOpenKey

.global ZwOpenKeyEx
ZwOpenKeyEx:
    b NtOpenKeyEx

.global ZwOpenKeyTransacted
ZwOpenKeyTransacted:
    b NtOpenKeyTransacted

.global ZwOpenKeyTransactedEx
ZwOpenKeyTransactedEx:
    b NtOpenKeyTransactedEx

.global ZwOpenKeyedEvent
ZwOpenKeyedEvent:
    b NtOpenKeyedEvent

.global ZwOpenMutant
ZwOpenMutant:
    b NtOpenMutant

.global ZwOpenProcess
ZwOpenProcess:
    b NtOpenProcess

.global ZwOpenProcessToken
ZwOpenProcessToken:
    b NtOpenProcessToken

.global ZwOpenProcessTokenEx
ZwOpenProcessTokenEx:
    b NtOpenProcessTokenEx

.global ZwOpenSection
ZwOpenSection:
    b NtOpenSection

.global ZwOpenSemaphore
ZwOpenSemaphore:
    b NtOpenSemaphore

.global ZwOpenSymbolicLinkObject
ZwOpenSymbolicLinkObject:
    b NtOpenSymbolicLinkObject

.global ZwOpenThread
ZwOpenThread:
    b NtOpenThread

.global ZwOpenThreadToken
ZwOpenThreadToken:
    b NtOpenThreadToken

.global ZwOpenThreadTokenEx
ZwOpenThreadTokenEx:
    b NtOpenThreadTokenEx

.global ZwOpenTimer
ZwOpenTimer:
    b NtOpenTimer

.global ZwPowerInformation
ZwPowerInformation:
    b NtPowerInformation

.global ZwPrivilegeCheck
ZwPrivilegeCheck:
    b NtPrivilegeCheck

.global ZwProtectVirtualMemory
ZwProtectVirtualMemory:
    b NtProtectVirtualMemory

.global ZwPulseEvent
ZwPulseEvent:
    b NtPulseEvent

.global ZwQueryAttributesFile
ZwQueryAttributesFile:
    b NtQueryAttributesFile

.global ZwQueryDefaultLocale
ZwQueryDefaultLocale:
    b NtQueryDefaultLocale

.global ZwQueryDefaultUILanguage
ZwQueryDefaultUILanguage:
    b NtQueryDefaultUILanguage

.global ZwQueryDirectoryFile
ZwQueryDirectoryFile:
    b NtQueryDirectoryFile

.global ZwQueryDirectoryObject
ZwQueryDirectoryObject:
    b NtQueryDirectoryObject

.global ZwQueryEaFile
ZwQueryEaFile:
    b NtQueryEaFile

.global ZwQueryEvent
ZwQueryEvent:
    b NtQueryEvent

.global ZwQueryFullAttributesFile
ZwQueryFullAttributesFile:
    b NtQueryFullAttributesFile

.global ZwQueryInformationAtom
ZwQueryInformationAtom:
    b NtQueryInformationAtom

.global ZwQueryInformationFile
ZwQueryInformationFile:
    b NtQueryInformationFile

.global ZwQueryInformationJobObject
ZwQueryInformationJobObject:
    b NtQueryInformationJobObject

.global ZwQueryInformationProcess
ZwQueryInformationProcess:
    b NtQueryInformationProcess

.global ZwQueryInformationThread
ZwQueryInformationThread:
    b NtQueryInformationThread

.global ZwQueryInformationToken
ZwQueryInformationToken:
    b NtQueryInformationToken

.global ZwQueryInstallUILanguage
ZwQueryInstallUILanguage:
    b NtQueryInstallUILanguage

.global ZwQueryIoCompletion
ZwQueryIoCompletion:
    b NtQueryIoCompletion

.global ZwQueryKey
ZwQueryKey:
    b NtQueryKey

.global ZwQueryLicenseValue
ZwQueryLicenseValue:
    b NtQueryLicenseValue

.global ZwQueryMultipleValueKey
ZwQueryMultipleValueKey:
    b NtQueryMultipleValueKey

.global ZwQueryMutant
ZwQueryMutant:
    b NtQueryMutant

.global ZwQueryObject
ZwQueryObject:
    b NtQueryObject

.global ZwQueryPerformanceCounter
ZwQueryPerformanceCounter:
    b NtQueryPerformanceCounter

.global ZwQuerySection
ZwQuerySection:
    b NtQuerySection

.global ZwQuerySecurityObject
ZwQuerySecurityObject:
    b NtQuerySecurityObject

.global ZwQuerySemaphore
ZwQuerySemaphore:
    b NtQuerySemaphore

.global ZwQuerySymbolicLinkObject
ZwQuerySymbolicLinkObject:
    b NtQuerySymbolicLinkObject

.global ZwQuerySystemEnvironmentValue
ZwQuerySystemEnvironmentValue:
    b NtQuerySystemEnvironmentValue

.global ZwQuerySystemEnvironmentValueEx
ZwQuerySystemEnvironmentValueEx:
    b NtQuerySystemEnvironmentValueEx

.global ZwQuerySystemInformation
ZwQuerySystemInformation:
    b NtQuerySystemInformation

.global ZwQuerySystemInformationEx
ZwQuerySystemInformationEx:
    b NtQuerySystemInformationEx

.global ZwQuerySystemTime
ZwQuerySystemTime:
    b NtQuerySystemTime

.global ZwQueryTimer
ZwQueryTimer:
    b NtQueryTimer

.global ZwQueryTimerResolution
ZwQueryTimerResolution:
    b NtQueryTimerResolution

.global ZwQueryValueKey
ZwQueryValueKey:
    b NtQueryValueKey

.global ZwQueryVirtualMemory
ZwQueryVirtualMemory:
    b NtQueryVirtualMemory

.global ZwQueryVolumeInformationFile
ZwQueryVolumeInformationFile:
    b NtQueryVolumeInformationFile

.global ZwQueueApcThread
ZwQueueApcThread:
    b NtQueueApcThread

.global ZwQueueApcThreadEx
ZwQueueApcThreadEx:
    b NtQueueApcThreadEx

.global ZwQueueApcThreadEx2
ZwQueueApcThreadEx2:
    b NtQueueApcThreadEx2

.global ZwRaiseException
ZwRaiseException:
    b NtRaiseException

.global ZwRaiseHardError
ZwRaiseHardError:
    b NtRaiseHardError

.global ZwReadFile
ZwReadFile:
    b NtReadFile

.global ZwReadFileScatter
ZwReadFileScatter:
    b NtReadFileScatter

.global ZwReadRequestData
ZwReadRequestData:
    b NtReadRequestData

.global ZwReadVirtualMemory
ZwReadVirtualMemory:
    b NtReadVirtualMemory

.global ZwRegisterThreadTerminatePort
ZwRegisterThreadTerminatePort:
    b NtRegisterThreadTerminatePort

.global ZwReleaseKeyedEvent
ZwReleaseKeyedEvent:
    b NtReleaseKeyedEvent

.global ZwReleaseMutant
ZwReleaseMutant:
    b NtReleaseMutant

.global ZwReleaseSemaphore
ZwReleaseSemaphore:
    b NtReleaseSemaphore

.global ZwRemoveIoCompletion
ZwRemoveIoCompletion:
    b NtRemoveIoCompletion

.global ZwRemoveIoCompletionEx
ZwRemoveIoCompletionEx:
    b NtRemoveIoCompletionEx

.global ZwRemoveProcessDebug
ZwRemoveProcessDebug:
    b NtRemoveProcessDebug

.global ZwRenameKey
ZwRenameKey:
    b NtRenameKey

.global ZwReplaceKey
ZwReplaceKey:
    b NtReplaceKey

.global ZwReplyPort
ZwReplyPort:
    b NtReplyPort

.global ZwReplyWaitReceivePort
ZwReplyWaitReceivePort:
    b NtReplyWaitReceivePort

.global ZwReplyWaitReceivePortEx
ZwReplyWaitReceivePortEx:
    b NtReplyWaitReceivePortEx

.global ZwRequestWaitReplyPort
ZwRequestWaitReplyPort:
    b NtRequestWaitReplyPort

.global ZwResetEvent
ZwResetEvent:
    b NtResetEvent

.global ZwResetWriteWatch
ZwResetWriteWatch:
    b NtResetWriteWatch

.global ZwRestoreKey
ZwRestoreKey:
    b NtRestoreKey

.global ZwResumeProcess
ZwResumeProcess:
    b NtResumeProcess

.global ZwResumeThread
ZwResumeThread:
    b NtResumeThread

.global ZwRollbackTransaction
ZwRollbackTransaction:
    b NtRollbackTransaction

.global ZwSaveKey
ZwSaveKey:
    b NtSaveKey

.global ZwSecureConnectPort
ZwSecureConnectPort:
    b NtSecureConnectPort

.global ZwSetContextThread
ZwSetContextThread:
    b NtSetContextThread

.global ZwSetDebugFilterState
ZwSetDebugFilterState:
    b NtSetDebugFilterState

.global ZwSetDefaultLocale
ZwSetDefaultLocale:
    b NtSetDefaultLocale

.global ZwSetDefaultUILanguage
ZwSetDefaultUILanguage:
    b NtSetDefaultUILanguage

.global ZwSetEaFile
ZwSetEaFile:
    b NtSetEaFile

.global ZwSetEvent
ZwSetEvent:
    b NtSetEvent

.global ZwSetEventBoostPriority
ZwSetEventBoostPriority:
    b NtSetEventBoostPriority

.global ZwSetInformationDebugObject
ZwSetInformationDebugObject:
    b NtSetInformationDebugObject

.global ZwSetInformationFile
ZwSetInformationFile:
    b NtSetInformationFile

.global ZwSetInformationJobObject
ZwSetInformationJobObject:
    b NtSetInformationJobObject

.global ZwSetInformationKey
ZwSetInformationKey:
    b NtSetInformationKey

.global ZwSetInformationObject
ZwSetInformationObject:
    b NtSetInformationObject

.global ZwSetInformationProcess
ZwSetInformationProcess:
    b NtSetInformationProcess

.global ZwSetInformationThread
ZwSetInformationThread:
    b NtSetInformationThread

.global ZwSetInformationToken
ZwSetInformationToken:
    b NtSetInformationToken

.global ZwSetInformationVirtualMemory
ZwSetInformationVirtualMemory:
    b NtSetInformationVirtualMemory

.global ZwSetIntervalProfile
ZwSetIntervalProfile:
    b NtSetIntervalProfile

.global ZwSetIoCompletion
ZwSetIoCompletion:
    b NtSetIoCompletion

.global ZwSetIoCompletionEx
ZwSetIoCompletionEx:
    b NtSetIoCompletionEx

.global ZwSetLdtEntries
ZwSetLdtEntries:
    b NtSetLdtEntries

.global ZwSetSecurityObject
ZwSetSecurityObject:
    b NtSetSecurityObject

.global ZwSetSystemInformation
ZwSetSystemInformation:
    b NtSetSystemInformation

.global ZwSetSystemTime
ZwSetSystemTime:
    b NtSetSystemTime

.global ZwSetThreadExecutionState
ZwSetThreadExecutionState:
    b NtSetThreadExecutionState

.global ZwSetTimer
ZwSetTimer:
    b NtSetTimer

.global ZwSetTimerResolution
ZwSetTimerResolution:
    b NtSetTimerResolution

.global ZwSetValueKey
ZwSetValueKey:
    b NtSetValueKey

.global ZwSetVolumeInformationFile
ZwSetVolumeInformationFile:
    b NtSetVolumeInformationFile

.global ZwShutdownSystem
ZwShutdownSystem:
    b NtShutdownSystem

.global ZwSignalAndWaitForSingleObject
ZwSignalAndWaitForSingleObject:
    b NtSignalAndWaitForSingleObject

.global ZwSuspendProcess
ZwSuspendProcess:
    b NtSuspendProcess

.global ZwSuspendThread
ZwSuspendThread:
    b NtSuspendThread

.global ZwSystemDebugControl
ZwSystemDebugControl:
    b NtSystemDebugControl

.global ZwTerminateJobObject
ZwTerminateJobObject:
    b NtTerminateJobObject

.global ZwTerminateProcess
ZwTerminateProcess:
    b NtTerminateProcess

.global ZwTerminateThread
ZwTerminateThread:
    b NtTerminateThread

.global ZwTestAlert
ZwTestAlert:
    b NtTestAlert

.global ZwTraceControl
ZwTraceControl:
    b NtTraceControl

.global ZwTraceEvent
ZwTraceEvent:
    b NtTraceEvent

.global ZwUnloadDriver
ZwUnloadDriver:
    b NtUnloadDriver

.global ZwUnloadKey
ZwUnloadKey:
    b NtUnloadKey

.global ZwUnlockFile
ZwUnlockFile:
    b NtUnlockFile

.global ZwUnlockVirtualMemory
ZwUnlockVirtualMemory:
    b NtUnlockVirtualMemory

.global ZwUnmapViewOfSection
ZwUnmapViewOfSection:
    b NtUnmapViewOfSection

.global ZwUnmapViewOfSectionEx
ZwUnmapViewOfSectionEx:
    b NtUnmapViewOfSectionEx

.global ZwWaitForAlertByThreadId
ZwWaitForAlertByThreadId:
    b NtWaitForAlertByThreadId

.global ZwWaitForDebugEvent
ZwWaitForDebugEvent:
    b NtWaitForDebugEvent

.global ZwWaitForKeyedEvent
ZwWaitForKeyedEvent:
    b NtWaitForKeyedEvent

.global ZwWaitForMultipleObjects
ZwWaitForMultipleObjects:
    b NtWaitForMultipleObjects

.global ZwWaitForMultipleObjects32
ZwWaitForMultipleObjects32:
    b NtWaitForMultipleObjects32

.global ZwWaitForSingleObject
ZwWaitForSingleObject:
    b NtWaitForSingleObject

.global ZwWorkerFactoryWorkerReady
ZwWorkerFactoryWorkerReady:
    b NtWorkerFactoryWorkerReady

.global ZwWriteFile
ZwWriteFile:
    b NtWriteFile

.global ZwWriteFileGather
ZwWriteFileGather:
    b NtWriteFileGather

.global ZwWriteRequestData
ZwWriteRequestData:
    b NtWriteRequestData

.global ZwWriteVirtualMemory
ZwWriteVirtualMemory:
    b NtWriteVirtualMemory

.global ZwYieldExecution
ZwYieldExecution:
    b NtYieldExecution


.global ZwGetContextThread
ZwGetContextThread:
    b NtGetContextThread

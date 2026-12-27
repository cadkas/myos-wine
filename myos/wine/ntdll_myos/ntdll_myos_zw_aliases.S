/* Copyright (c) 2026-2027 by Christian Kassler, CAD-KAS Kassler Computersoftware GbR, https://www.cadkas.com
 * Made for and linked with Wine (https://www.winehq.org); what comes from Wine keeps its licence, LGPL 2.1 or later. */
/* ntdll_myos_zw_aliases.S — Zw* -> Nt* forwarding thunks
 *
 * Every Zw* function is identical to its Nt* counterpart.
 * Each thunk is a single JMP instruction — zero overhead.
 * Auto-generated from Wine ntdll.spec — do not edit manually.
 */

.text

.global ZwAcceptConnectPort
ZwAcceptConnectPort:
    jmp NtAcceptConnectPort

.global ZwAccessCheck
ZwAccessCheck:
    jmp NtAccessCheck

.global ZwAccessCheckAndAuditAlarm
ZwAccessCheckAndAuditAlarm:
    jmp NtAccessCheckAndAuditAlarm

.global ZwAccessCheckByTypeAndAuditAlarm
ZwAccessCheckByTypeAndAuditAlarm:
    jmp NtAccessCheckByTypeAndAuditAlarm

.global ZwAddAtom
ZwAddAtom:
    jmp NtAddAtom

.global ZwAdjustGroupsToken
ZwAdjustGroupsToken:
    jmp NtAdjustGroupsToken

.global ZwAdjustPrivilegesToken
ZwAdjustPrivilegesToken:
    jmp NtAdjustPrivilegesToken

.global ZwAlertMultipleThreadByThreadId
ZwAlertMultipleThreadByThreadId:
    jmp NtAlertMultipleThreadByThreadId

.global ZwAlertResumeThread
ZwAlertResumeThread:
    jmp NtAlertResumeThread

.global ZwAlertThread
ZwAlertThread:
    jmp NtAlertThread

.global ZwAlertThreadByThreadId
ZwAlertThreadByThreadId:
    jmp NtAlertThreadByThreadId

.global ZwAllocateLocallyUniqueId
ZwAllocateLocallyUniqueId:
    jmp NtAllocateLocallyUniqueId

.global ZwAllocateReserveObject
ZwAllocateReserveObject:
    jmp NtAllocateReserveObject

.global ZwAllocateUuids
ZwAllocateUuids:
    jmp NtAllocateUuids

.global ZwAllocateVirtualMemory
ZwAllocateVirtualMemory:
    jmp NtAllocateVirtualMemory

.global ZwAllocateVirtualMemoryEx
ZwAllocateVirtualMemoryEx:
    jmp NtAllocateVirtualMemoryEx

.global ZwApphelpCacheControl
ZwApphelpCacheControl:
    jmp NtApphelpCacheControl

.global ZwAreMappedFilesTheSame
ZwAreMappedFilesTheSame:
    jmp NtAreMappedFilesTheSame

.global ZwAssignProcessToJobObject
ZwAssignProcessToJobObject:
    jmp NtAssignProcessToJobObject

.global ZwAssociateWaitCompletionPacket
ZwAssociateWaitCompletionPacket:
    jmp NtAssociateWaitCompletionPacket

.global ZwCallbackReturn
ZwCallbackReturn:
    jmp NtCallbackReturn

.global ZwCancelIoFile
ZwCancelIoFile:
    jmp NtCancelIoFile

.global ZwCancelIoFileEx
ZwCancelIoFileEx:
    jmp NtCancelIoFileEx

.global ZwCancelWaitCompletionPacket
ZwCancelWaitCompletionPacket:
    jmp NtCancelWaitCompletionPacket

.global ZwCancelSynchronousIoFile
ZwCancelSynchronousIoFile:
    jmp NtCancelSynchronousIoFile

.global ZwCancelTimer
ZwCancelTimer:
    jmp NtCancelTimer

.global ZwClearEvent
ZwClearEvent:
    jmp NtClearEvent

.global ZwClose
ZwClose:
    jmp NtClose

.global ZwCloseObjectAuditAlarm
ZwCloseObjectAuditAlarm:
    jmp NtCloseObjectAuditAlarm

.global ZwCommitTransaction
ZwCommitTransaction:
    jmp NtCommitTransaction

.global ZwCompareObjects
ZwCompareObjects:
    jmp NtCompareObjects

.global ZwCompareTokens
ZwCompareTokens:
    jmp NtCompareTokens

.global ZwCompleteConnectPort
ZwCompleteConnectPort:
    jmp NtCompleteConnectPort

.global ZwConnectPort
ZwConnectPort:
    jmp NtConnectPort

.global ZwContinue
ZwContinue:
    jmp NtContinue

.global ZwContinueEx
ZwContinueEx:
    jmp NtContinueEx

.global ZwConvertBetweenAuxiliaryCounterAndPerformanceCounter
ZwConvertBetweenAuxiliaryCounterAndPerformanceCounter:
    jmp NtConvertBetweenAuxiliaryCounterAndPerformanceCounter

.global ZwCreateDebugObject
ZwCreateDebugObject:
    jmp NtCreateDebugObject

.global ZwCreateDirectoryObject
ZwCreateDirectoryObject:
    jmp NtCreateDirectoryObject

.global ZwCreateEvent
ZwCreateEvent:
    jmp NtCreateEvent

.global ZwCreateFile
ZwCreateFile:
    jmp NtCreateFile

.global ZwCreateIoCompletion
ZwCreateIoCompletion:
    jmp NtCreateIoCompletion

.global ZwCreateWaitCompletionPacket
ZwCreateWaitCompletionPacket:
    jmp NtCreateWaitCompletionPacket

.global ZwCreateJobObject
ZwCreateJobObject:
    jmp NtCreateJobObject

.global ZwCreateKey
ZwCreateKey:
    jmp NtCreateKey

.global ZwCreateKeyTransacted
ZwCreateKeyTransacted:
    jmp NtCreateKeyTransacted

.global ZwCreateKeyedEvent
ZwCreateKeyedEvent:
    jmp NtCreateKeyedEvent

.global ZwCreateLowBoxToken
ZwCreateLowBoxToken:
    jmp NtCreateLowBoxToken

.global ZwCreateMailslotFile
ZwCreateMailslotFile:
    jmp NtCreateMailslotFile

.global ZwCreateMutant
ZwCreateMutant:
    jmp NtCreateMutant

.global ZwCreateNamedPipeFile
ZwCreateNamedPipeFile:
    jmp NtCreateNamedPipeFile

.global ZwCreatePagingFile
ZwCreatePagingFile:
    jmp NtCreatePagingFile

.global ZwCreatePort
ZwCreatePort:
    jmp NtCreatePort

.global ZwCreateProcessEx
ZwCreateProcessEx:
    jmp NtCreateProcessEx

.global ZwCreateSection
ZwCreateSection:
    jmp NtCreateSection

.global ZwCreateSectionEx
ZwCreateSectionEx:
    jmp NtCreateSectionEx

.global ZwCreateSemaphore
ZwCreateSemaphore:
    jmp NtCreateSemaphore

.global ZwCreateSymbolicLinkObject
ZwCreateSymbolicLinkObject:
    jmp NtCreateSymbolicLinkObject

.global ZwCreateThread
ZwCreateThread:
    jmp NtCreateThread

.global ZwCreateThreadEx
ZwCreateThreadEx:
    jmp NtCreateThreadEx

.global ZwCreateTimer
ZwCreateTimer:
    jmp NtCreateTimer

.global ZwCreateToken
ZwCreateToken:
    jmp NtCreateToken

.global ZwCreateTransaction
ZwCreateTransaction:
    jmp NtCreateTransaction

.global ZwCreateUserProcess
ZwCreateUserProcess:
    jmp NtCreateUserProcess

.global ZwDebugActiveProcess
ZwDebugActiveProcess:
    jmp NtDebugActiveProcess

.global ZwDebugContinue
ZwDebugContinue:
    jmp NtDebugContinue

.global ZwDelayExecution
ZwDelayExecution:
    jmp NtDelayExecution

.global ZwDeleteAtom
ZwDeleteAtom:
    jmp NtDeleteAtom

.global ZwDeleteFile
ZwDeleteFile:
    jmp NtDeleteFile

.global ZwDeleteKey
ZwDeleteKey:
    jmp NtDeleteKey

.global ZwDeleteValueKey
ZwDeleteValueKey:
    jmp NtDeleteValueKey

.global ZwDeviceIoControlFile
ZwDeviceIoControlFile:
    jmp NtDeviceIoControlFile

.global ZwDisplayString
ZwDisplayString:
    jmp NtDisplayString

.global ZwDuplicateObject
ZwDuplicateObject:
    jmp NtDuplicateObject

.global ZwDuplicateToken
ZwDuplicateToken:
    jmp NtDuplicateToken

.global ZwEnumerateKey
ZwEnumerateKey:
    jmp NtEnumerateKey

.global ZwEnumerateValueKey
ZwEnumerateValueKey:
    jmp NtEnumerateValueKey

.global ZwFilterToken
ZwFilterToken:
    jmp NtFilterToken

.global ZwFindAtom
ZwFindAtom:
    jmp NtFindAtom

.global ZwFlushBuffersFile
ZwFlushBuffersFile:
    jmp NtFlushBuffersFile

.global ZwFlushBuffersFileEx
ZwFlushBuffersFileEx:
    jmp NtFlushBuffersFileEx

.global ZwFlushInstructionCache
ZwFlushInstructionCache:
    jmp NtFlushInstructionCache

.global ZwFlushKey
ZwFlushKey:
    jmp NtFlushKey

.global ZwFlushProcessWriteBuffers
ZwFlushProcessWriteBuffers:
    jmp NtFlushProcessWriteBuffers

.global ZwFlushVirtualMemory
ZwFlushVirtualMemory:
    jmp NtFlushVirtualMemory

.global ZwFreeVirtualMemory
ZwFreeVirtualMemory:
    jmp NtFreeVirtualMemory

.global ZwFsControlFile
ZwFsControlFile:
    jmp NtFsControlFile

.global ZwGetCurrentProcessorNumber
ZwGetCurrentProcessorNumber:
    jmp NtGetCurrentProcessorNumber

.global ZwGetNextProcess
ZwGetNextProcess:
    jmp NtGetNextProcess

.global ZwGetNextThread
ZwGetNextThread:
    jmp NtGetNextThread

.global ZwGetNlsSectionPtr
ZwGetNlsSectionPtr:
    jmp NtGetNlsSectionPtr

.global ZwGetWriteWatch
ZwGetWriteWatch:
    jmp NtGetWriteWatch

.global ZwImpersonateAnonymousToken
ZwImpersonateAnonymousToken:
    jmp NtImpersonateAnonymousToken

.global ZwImpersonateClientOfPort
ZwImpersonateClientOfPort:
    jmp NtImpersonateClientOfPort

.global ZwInitializeNlsFiles
ZwInitializeNlsFiles:
    jmp NtInitializeNlsFiles

.global ZwInitiatePowerAction
ZwInitiatePowerAction:
    jmp NtInitiatePowerAction

.global ZwIsProcessInJob
ZwIsProcessInJob:
    jmp NtIsProcessInJob

.global ZwListenPort
ZwListenPort:
    jmp NtListenPort

.global ZwLoadDriver
ZwLoadDriver:
    jmp NtLoadDriver

.global ZwLoadKey
ZwLoadKey:
    jmp NtLoadKey

.global ZwLoadKey2
ZwLoadKey2:
    jmp NtLoadKey2

.global ZwLoadKeyEx
ZwLoadKeyEx:
    jmp NtLoadKeyEx

.global ZwLockFile
ZwLockFile:
    jmp NtLockFile

.global ZwLockVirtualMemory
ZwLockVirtualMemory:
    jmp NtLockVirtualMemory

.global ZwMakePermanentObject
ZwMakePermanentObject:
    jmp NtMakePermanentObject

.global ZwMakeTemporaryObject
ZwMakeTemporaryObject:
    jmp NtMakeTemporaryObject

.global ZwMapUserPhysicalPagesScatter
ZwMapUserPhysicalPagesScatter:
    jmp NtMapUserPhysicalPagesScatter

.global ZwMapViewOfSection
ZwMapViewOfSection:
    jmp NtMapViewOfSection

.global ZwMapViewOfSectionEx
ZwMapViewOfSectionEx:
    jmp NtMapViewOfSectionEx

.global ZwNotifyChangeDirectoryFile
ZwNotifyChangeDirectoryFile:
    jmp NtNotifyChangeDirectoryFile

.global ZwNotifyChangeKey
ZwNotifyChangeKey:
    jmp NtNotifyChangeKey

.global ZwNotifyChangeMultipleKeys
ZwNotifyChangeMultipleKeys:
    jmp NtNotifyChangeMultipleKeys

.global ZwOpenDirectoryObject
ZwOpenDirectoryObject:
    jmp NtOpenDirectoryObject

.global ZwOpenEvent
ZwOpenEvent:
    jmp NtOpenEvent

.global ZwOpenFile
ZwOpenFile:
    jmp NtOpenFile

.global ZwOpenIoCompletion
ZwOpenIoCompletion:
    jmp NtOpenIoCompletion

.global ZwOpenJobObject
ZwOpenJobObject:
    jmp NtOpenJobObject

.global ZwOpenKey
ZwOpenKey:
    jmp NtOpenKey

.global ZwOpenKeyEx
ZwOpenKeyEx:
    jmp NtOpenKeyEx

.global ZwOpenKeyTransacted
ZwOpenKeyTransacted:
    jmp NtOpenKeyTransacted

.global ZwOpenKeyTransactedEx
ZwOpenKeyTransactedEx:
    jmp NtOpenKeyTransactedEx

.global ZwOpenKeyedEvent
ZwOpenKeyedEvent:
    jmp NtOpenKeyedEvent

.global ZwOpenMutant
ZwOpenMutant:
    jmp NtOpenMutant

.global ZwOpenProcess
ZwOpenProcess:
    jmp NtOpenProcess

.global ZwOpenProcessToken
ZwOpenProcessToken:
    jmp NtOpenProcessToken

.global ZwOpenProcessTokenEx
ZwOpenProcessTokenEx:
    jmp NtOpenProcessTokenEx

.global ZwOpenSection
ZwOpenSection:
    jmp NtOpenSection

.global ZwOpenSemaphore
ZwOpenSemaphore:
    jmp NtOpenSemaphore

.global ZwOpenSymbolicLinkObject
ZwOpenSymbolicLinkObject:
    jmp NtOpenSymbolicLinkObject

.global ZwOpenThread
ZwOpenThread:
    jmp NtOpenThread

.global ZwOpenThreadToken
ZwOpenThreadToken:
    jmp NtOpenThreadToken

.global ZwOpenThreadTokenEx
ZwOpenThreadTokenEx:
    jmp NtOpenThreadTokenEx

.global ZwOpenTimer
ZwOpenTimer:
    jmp NtOpenTimer

.global ZwPowerInformation
ZwPowerInformation:
    jmp NtPowerInformation

.global ZwPrivilegeCheck
ZwPrivilegeCheck:
    jmp NtPrivilegeCheck

.global ZwProtectVirtualMemory
ZwProtectVirtualMemory:
    jmp NtProtectVirtualMemory

.global ZwPulseEvent
ZwPulseEvent:
    jmp NtPulseEvent

.global ZwQueryAttributesFile
ZwQueryAttributesFile:
    jmp NtQueryAttributesFile

.global ZwQueryDefaultLocale
ZwQueryDefaultLocale:
    jmp NtQueryDefaultLocale

.global ZwQueryDefaultUILanguage
ZwQueryDefaultUILanguage:
    jmp NtQueryDefaultUILanguage

.global ZwQueryDirectoryFile
ZwQueryDirectoryFile:
    jmp NtQueryDirectoryFile

.global ZwQueryDirectoryObject
ZwQueryDirectoryObject:
    jmp NtQueryDirectoryObject

.global ZwQueryEaFile
ZwQueryEaFile:
    jmp NtQueryEaFile

.global ZwQueryEvent
ZwQueryEvent:
    jmp NtQueryEvent

.global ZwQueryFullAttributesFile
ZwQueryFullAttributesFile:
    jmp NtQueryFullAttributesFile

.global ZwQueryInformationAtom
ZwQueryInformationAtom:
    jmp NtQueryInformationAtom

.global ZwQueryInformationFile
ZwQueryInformationFile:
    jmp NtQueryInformationFile

.global ZwQueryInformationJobObject
ZwQueryInformationJobObject:
    jmp NtQueryInformationJobObject

.global ZwQueryInformationProcess
ZwQueryInformationProcess:
    jmp NtQueryInformationProcess

.global ZwQueryInformationThread
ZwQueryInformationThread:
    jmp NtQueryInformationThread

.global ZwQueryInformationToken
ZwQueryInformationToken:
    jmp NtQueryInformationToken

.global ZwQueryInstallUILanguage
ZwQueryInstallUILanguage:
    jmp NtQueryInstallUILanguage

.global ZwQueryIoCompletion
ZwQueryIoCompletion:
    jmp NtQueryIoCompletion

.global ZwQueryKey
ZwQueryKey:
    jmp NtQueryKey

.global ZwQueryLicenseValue
ZwQueryLicenseValue:
    jmp NtQueryLicenseValue

.global ZwQueryMultipleValueKey
ZwQueryMultipleValueKey:
    jmp NtQueryMultipleValueKey

.global ZwQueryMutant
ZwQueryMutant:
    jmp NtQueryMutant

.global ZwQueryObject
ZwQueryObject:
    jmp NtQueryObject

.global ZwQueryPerformanceCounter
ZwQueryPerformanceCounter:
    jmp NtQueryPerformanceCounter

.global ZwQuerySection
ZwQuerySection:
    jmp NtQuerySection

.global ZwQuerySecurityObject
ZwQuerySecurityObject:
    jmp NtQuerySecurityObject

.global ZwQuerySemaphore
ZwQuerySemaphore:
    jmp NtQuerySemaphore

.global ZwQuerySymbolicLinkObject
ZwQuerySymbolicLinkObject:
    jmp NtQuerySymbolicLinkObject

.global ZwQuerySystemEnvironmentValue
ZwQuerySystemEnvironmentValue:
    jmp NtQuerySystemEnvironmentValue

.global ZwQuerySystemEnvironmentValueEx
ZwQuerySystemEnvironmentValueEx:
    jmp NtQuerySystemEnvironmentValueEx

.global ZwQuerySystemInformation
ZwQuerySystemInformation:
    jmp NtQuerySystemInformation

.global ZwQuerySystemInformationEx
ZwQuerySystemInformationEx:
    jmp NtQuerySystemInformationEx

.global ZwQuerySystemTime
ZwQuerySystemTime:
    jmp NtQuerySystemTime

.global ZwQueryTimer
ZwQueryTimer:
    jmp NtQueryTimer

.global ZwQueryTimerResolution
ZwQueryTimerResolution:
    jmp NtQueryTimerResolution

.global ZwQueryValueKey
ZwQueryValueKey:
    jmp NtQueryValueKey

.global ZwQueryVirtualMemory
ZwQueryVirtualMemory:
    jmp NtQueryVirtualMemory

.global ZwQueryVolumeInformationFile
ZwQueryVolumeInformationFile:
    jmp NtQueryVolumeInformationFile

.global ZwQueueApcThread
ZwQueueApcThread:
    jmp NtQueueApcThread

.global ZwQueueApcThreadEx
ZwQueueApcThreadEx:
    jmp NtQueueApcThreadEx

.global ZwQueueApcThreadEx2
ZwQueueApcThreadEx2:
    jmp NtQueueApcThreadEx2

.global ZwRaiseException
ZwRaiseException:
    jmp NtRaiseException

.global ZwRaiseHardError
ZwRaiseHardError:
    jmp NtRaiseHardError

.global ZwReadFile
ZwReadFile:
    jmp NtReadFile

.global ZwReadFileScatter
ZwReadFileScatter:
    jmp NtReadFileScatter

.global ZwReadRequestData
ZwReadRequestData:
    jmp NtReadRequestData

.global ZwReadVirtualMemory
ZwReadVirtualMemory:
    jmp NtReadVirtualMemory

.global ZwRegisterThreadTerminatePort
ZwRegisterThreadTerminatePort:
    jmp NtRegisterThreadTerminatePort

.global ZwReleaseKeyedEvent
ZwReleaseKeyedEvent:
    jmp NtReleaseKeyedEvent

.global ZwReleaseMutant
ZwReleaseMutant:
    jmp NtReleaseMutant

.global ZwReleaseSemaphore
ZwReleaseSemaphore:
    jmp NtReleaseSemaphore

.global ZwRemoveIoCompletion
ZwRemoveIoCompletion:
    jmp NtRemoveIoCompletion

.global ZwRemoveIoCompletionEx
ZwRemoveIoCompletionEx:
    jmp NtRemoveIoCompletionEx

.global ZwRemoveProcessDebug
ZwRemoveProcessDebug:
    jmp NtRemoveProcessDebug

.global ZwRenameKey
ZwRenameKey:
    jmp NtRenameKey

.global ZwReplaceKey
ZwReplaceKey:
    jmp NtReplaceKey

.global ZwReplyPort
ZwReplyPort:
    jmp NtReplyPort

.global ZwReplyWaitReceivePort
ZwReplyWaitReceivePort:
    jmp NtReplyWaitReceivePort

.global ZwReplyWaitReceivePortEx
ZwReplyWaitReceivePortEx:
    jmp NtReplyWaitReceivePortEx

.global ZwRequestWaitReplyPort
ZwRequestWaitReplyPort:
    jmp NtRequestWaitReplyPort

.global ZwResetEvent
ZwResetEvent:
    jmp NtResetEvent

.global ZwResetWriteWatch
ZwResetWriteWatch:
    jmp NtResetWriteWatch

.global ZwRestoreKey
ZwRestoreKey:
    jmp NtRestoreKey

.global ZwResumeProcess
ZwResumeProcess:
    jmp NtResumeProcess

.global ZwResumeThread
ZwResumeThread:
    jmp NtResumeThread

.global ZwRollbackTransaction
ZwRollbackTransaction:
    jmp NtRollbackTransaction

.global ZwSaveKey
ZwSaveKey:
    jmp NtSaveKey

.global ZwSecureConnectPort
ZwSecureConnectPort:
    jmp NtSecureConnectPort

.global ZwSetContextThread
ZwSetContextThread:
    jmp NtSetContextThread

.global ZwSetDebugFilterState
ZwSetDebugFilterState:
    jmp NtSetDebugFilterState

.global ZwSetDefaultLocale
ZwSetDefaultLocale:
    jmp NtSetDefaultLocale

.global ZwSetDefaultUILanguage
ZwSetDefaultUILanguage:
    jmp NtSetDefaultUILanguage

.global ZwSetEaFile
ZwSetEaFile:
    jmp NtSetEaFile

.global ZwSetEvent
ZwSetEvent:
    jmp NtSetEvent

.global ZwSetEventBoostPriority
ZwSetEventBoostPriority:
    jmp NtSetEventBoostPriority

.global ZwSetInformationDebugObject
ZwSetInformationDebugObject:
    jmp NtSetInformationDebugObject

.global ZwSetInformationFile
ZwSetInformationFile:
    jmp NtSetInformationFile

.global ZwSetInformationJobObject
ZwSetInformationJobObject:
    jmp NtSetInformationJobObject

.global ZwSetInformationKey
ZwSetInformationKey:
    jmp NtSetInformationKey

.global ZwSetInformationObject
ZwSetInformationObject:
    jmp NtSetInformationObject

.global ZwSetInformationProcess
ZwSetInformationProcess:
    jmp NtSetInformationProcess

.global ZwSetInformationThread
ZwSetInformationThread:
    jmp NtSetInformationThread

.global ZwSetInformationToken
ZwSetInformationToken:
    jmp NtSetInformationToken

.global ZwSetInformationVirtualMemory
ZwSetInformationVirtualMemory:
    jmp NtSetInformationVirtualMemory

.global ZwSetIntervalProfile
ZwSetIntervalProfile:
    jmp NtSetIntervalProfile

.global ZwSetIoCompletion
ZwSetIoCompletion:
    jmp NtSetIoCompletion

.global ZwSetIoCompletionEx
ZwSetIoCompletionEx:
    jmp NtSetIoCompletionEx

.global ZwSetLdtEntries
ZwSetLdtEntries:
    jmp NtSetLdtEntries

.global ZwSetSecurityObject
ZwSetSecurityObject:
    jmp NtSetSecurityObject

.global ZwSetSystemInformation
ZwSetSystemInformation:
    jmp NtSetSystemInformation

.global ZwSetSystemTime
ZwSetSystemTime:
    jmp NtSetSystemTime

.global ZwSetThreadExecutionState
ZwSetThreadExecutionState:
    jmp NtSetThreadExecutionState

.global ZwSetTimer
ZwSetTimer:
    jmp NtSetTimer

.global ZwSetTimerResolution
ZwSetTimerResolution:
    jmp NtSetTimerResolution

.global ZwSetValueKey
ZwSetValueKey:
    jmp NtSetValueKey

.global ZwSetVolumeInformationFile
ZwSetVolumeInformationFile:
    jmp NtSetVolumeInformationFile

.global ZwShutdownSystem
ZwShutdownSystem:
    jmp NtShutdownSystem

.global ZwSignalAndWaitForSingleObject
ZwSignalAndWaitForSingleObject:
    jmp NtSignalAndWaitForSingleObject

.global ZwSuspendProcess
ZwSuspendProcess:
    jmp NtSuspendProcess

.global ZwSuspendThread
ZwSuspendThread:
    jmp NtSuspendThread

.global ZwSystemDebugControl
ZwSystemDebugControl:
    jmp NtSystemDebugControl

.global ZwTerminateJobObject
ZwTerminateJobObject:
    jmp NtTerminateJobObject

.global ZwTerminateProcess
ZwTerminateProcess:
    jmp NtTerminateProcess

.global ZwTerminateThread
ZwTerminateThread:
    jmp NtTerminateThread

.global ZwTestAlert
ZwTestAlert:
    jmp NtTestAlert

.global ZwTraceControl
ZwTraceControl:
    jmp NtTraceControl

.global ZwTraceEvent
ZwTraceEvent:
    jmp NtTraceEvent

.global ZwUnloadDriver
ZwUnloadDriver:
    jmp NtUnloadDriver

.global ZwUnloadKey
ZwUnloadKey:
    jmp NtUnloadKey

.global ZwUnlockFile
ZwUnlockFile:
    jmp NtUnlockFile

.global ZwUnlockVirtualMemory
ZwUnlockVirtualMemory:
    jmp NtUnlockVirtualMemory

.global ZwUnmapViewOfSection
ZwUnmapViewOfSection:
    jmp NtUnmapViewOfSection

.global ZwUnmapViewOfSectionEx
ZwUnmapViewOfSectionEx:
    jmp NtUnmapViewOfSectionEx

.global ZwWaitForAlertByThreadId
ZwWaitForAlertByThreadId:
    jmp NtWaitForAlertByThreadId

.global ZwWaitForDebugEvent
ZwWaitForDebugEvent:
    jmp NtWaitForDebugEvent

.global ZwWaitForKeyedEvent
ZwWaitForKeyedEvent:
    jmp NtWaitForKeyedEvent

.global ZwWaitForMultipleObjects
ZwWaitForMultipleObjects:
    jmp NtWaitForMultipleObjects

.global ZwWaitForMultipleObjects32
ZwWaitForMultipleObjects32:
    jmp NtWaitForMultipleObjects32

.global ZwWaitForSingleObject
ZwWaitForSingleObject:
    jmp NtWaitForSingleObject

.global ZwWorkerFactoryWorkerReady
ZwWorkerFactoryWorkerReady:
    jmp NtWorkerFactoryWorkerReady

.global ZwWriteFile
ZwWriteFile:
    jmp NtWriteFile

.global ZwWriteFileGather
ZwWriteFileGather:
    jmp NtWriteFileGather

.global ZwWriteRequestData
ZwWriteRequestData:
    jmp NtWriteRequestData

.global ZwWriteVirtualMemory
ZwWriteVirtualMemory:
    jmp NtWriteVirtualMemory

.global ZwYieldExecution
ZwYieldExecution:
    jmp NtYieldExecution


.global ZwGetContextThread
ZwGetContextThread:
    jmp NtGetContextThread

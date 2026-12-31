1 stub DefaultInputHandler
@ stdcall AddPointerInteractionContext(ptr long)
@ stdcall BufferPointerPacketsInteractionContext(ptr long ptr)
@ stdcall CreateInteractionContext(ptr)
@ stdcall DestroyInteractionContext(ptr)
@ stdcall GetCrossSlideParameterInteractionContext(ptr long ptr)
@ stdcall GetInertiaParameterInteractionContext(ptr long ptr)
@ stdcall GetInteractionConfigurationInteractionContext(ptr long ptr)
@ stdcall GetMouseWheelParameterInteractionContext(ptr long ptr)
@ stdcall GetPropertyInteractionContext(ptr long ptr)
@ stdcall GetStateInteractionContext(ptr ptr ptr)
@ stdcall ProcessBufferedPacketsInteractionContext(ptr)
@ stdcall ProcessInertiaInteractionContext(ptr)
@ stdcall ProcessPointerFramesInteractionContext(ptr long long ptr)
@ stdcall RegisterOutputCallbackInteractionContext(ptr ptr ptr)
@ stdcall RemovePointerInteractionContext(ptr long)
@ stdcall ResetInteractionContext(ptr)
@ stdcall SetCrossSlideParametersInteractionContext(ptr long ptr)
@ stdcall SetInertiaParameterInteractionContext(ptr long float)
@ stdcall SetInteractionConfigurationInteractionContext(ptr long ptr)
@ stdcall SetMouseWheelParameterInteractionContext(ptr long float)
@ stdcall SetPivotInteractionContext(ptr float float float)
@ stdcall SetPropertyInteractionContext(ptr long long)
@ stdcall StopInteractionContext(ptr)

2500 stdcall @(ptr ptr ptr ptr ptr) GetInertiaEndInteractionContext
2501 stdcall @(ptr int64) ProcessInertiaWithTimeInteractionContext
2502 stdcall @(ptr int64) StopWithTimeInteractionContext
2503 stub @
2504 stdcall @(ptr int64) SetInertiaInitialTimeInteractionContext
2505 stdcall @(ptr int64 int64 int64 int64 ptr) OutputPredictionInteractionContext
2506 stub @

#include <NTEXP.H>

PVOID HeapHandle;

BOOL
__stdcall
_DllMainCRTStartup(
    IN PVOID DllHandle,
    IN UINT32 Reason,
    IN PVOID Reserved
    )
{
    if (Reason == DLL_PROCESS_ATTACH) HeapHandle = RtlProcessHeap();
    return TRUE;
}
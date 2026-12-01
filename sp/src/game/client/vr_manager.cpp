#include "cbase.h"
#ifdef EZ2_VR
#include "vr_manager.h"

#pragma warning(push)
#pragma warning(disable: 4005)
#include <windows.h>
#pragma warning(pop)

CVRManager g_EZ2VRManager;

void CVRManager::Init()
{
	HMODULE d3d9 = GetModuleHandleA("d3d9.dll");
	if (!d3d9)
		return;

	EZ2VR_GetBridgeVersionFn getBridgeVersion =
		reinterpret_cast<EZ2VR_GetBridgeVersionFn>(GetProcAddress(d3d9, "EZ2VR_GetBridgeVersion"));
	m_isActive = reinterpret_cast<EZ2VR_IsActiveFn>(GetProcAddress(d3d9, "EZ2VR_IsActive"));
	m_getRecommendedRenderTargetSize =
		reinterpret_cast<EZ2VR_GetRecommendedRenderTargetSizeFn>(GetProcAddress(d3d9, "EZ2VR_GetRecommendedRenderTargetSize"));
	m_setAutoSubmitBackbuffer =
		reinterpret_cast<EZ2VR_SetAutoSubmitBackbufferFn>(GetProcAddress(d3d9, "EZ2VR_SetAutoSubmitBackbuffer"));
	m_getLastError = reinterpret_cast<EZ2VR_GetLastErrorFn>(GetProcAddress(d3d9, "EZ2VR_GetLastError"));

	m_connected = getBridgeVersion && m_isActive && m_getRecommendedRenderTargetSize
		&& m_setAutoSubmitBackbuffer && m_getLastError
		&& getBridgeVersion() == EZ2VR_BRIDGE_VERSION;
	if (!m_connected || !m_isActive())
		return;

	uint32 width = 0;
	uint32 height = 0;
	m_getRecommendedRenderTargetSize(&width, &height);
	Msg("[EZ2VR] Bridge connected! Recommended RT: %ux%u\n", width, height);
	m_setAutoSubmitBackbuffer(1);
}

void CVRManager::PrintStatus() const
{
	if (!m_connected)
	{
		Msg("[EZ2VR] Bridge: disconnected\n");
		return;
	}

	char lastError[256] = {};
	m_getLastError(lastError, sizeof(lastError));
	uint32 width = 0;
	uint32 height = 0;
	m_getRecommendedRenderTargetSize(&width, &height);
	int active = m_isActive();
	Msg("[EZ2VR] Bridge: connected, active: %d, recommended RT: %ux%u, last error: %s\n",
		active, width, height, lastError[0] ? lastError : "(none)");
}

CON_COMMAND(ez2vr_status, "Prints EZ2 VR bridge status")
{
	g_EZ2VRManager.PrintStatus();
}
#endif

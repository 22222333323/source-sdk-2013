#ifdef EZ2_VR
#ifndef EZ2_VR_MANAGER_H
#define EZ2_VR_MANAGER_H

#include "ez2vr_bridge.h"

class CVRManager
{
public:
	void Init();
	void PrintStatus() const;
	bool IsConnected() const { return m_connected; }

private:
	bool m_connected = false;
	EZ2VR_IsActiveFn m_isActive = nullptr;
	EZ2VR_GetRecommendedRenderTargetSizeFn m_getRecommendedRenderTargetSize = nullptr;
	EZ2VR_SetAutoSubmitBackbufferFn m_setAutoSubmitBackbuffer = nullptr;
	EZ2VR_GetLastErrorFn m_getLastError = nullptr;
};

extern CVRManager g_EZ2VRManager;

#endif
#endif

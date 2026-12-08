#ifdef EZ2_VR
#ifndef EZ2_VR_MANAGER_H
#define EZ2_VR_MANAGER_H

#include "ez2vr_bridge.h"
#include "view_shared.h"
#include "mathlib/mathlib.h"

class ITexture;
class IMaterial;
class ICallQueue;

enum EZ2VRCaptureQueueStage
{
	EZ2VR_CAPTURE_QUEUE_EYE_BOUND,
	EZ2VR_CAPTURE_QUEUE_SCENE_RENDERED,
	EZ2VR_CAPTURE_QUEUE_CAPTURE_RETURNED,
	EZ2VR_CAPTURE_QUEUE_TARGET_RESTORED
};

class CVRManager
{
public:
	void Init();
	void PrintStatus() const;
	bool IsConnected() const { return m_connected; }
	bool IsEnabled() const;
	bool IsStereoRenderActive();
	bool BeginEyeRender( int eye );
	void EndEyeRender();
	bool ShouldHideFirstPersonBody() const;
	bool EnsureRenderTargets();
	bool GetEyeRenderTargetSize( uint32& width, uint32& height ) const;
	bool IsRenderingVREye() const { return m_bRenderingVREye; }
	int GetCurrentEye() const { return m_currentEye; }
	int GetDebugClearMode() const;
	ITexture* GetEyeTexture(int eye) const;
	void ApplyTracking(CViewSetup& view);
	bool ConfigureEyeView(CViewSetup& view, int eye);
	bool CaptureEye( int eye, ICallQueue* callQueue, uint32 width, uint32 height, uint32 frame );
	void QueueEyeQueueMarker( ICallQueue* callQueue, int eye, uint32 frame, EZ2VRCaptureQueueStage stage );
	void DrawDesktopMirror();
	void Recenter();
	void DebugPose() const;
	void StartPoseDeltaLogging();
	void ResetMapDiagnostics();
	void LogRenderTargetInfo(const CViewSetup& view);
	const Vector& GetHeadOrigin() const { return m_headOrigin; }

private:
	bool ReadPose(float pose[12], int& valid) const;
	bool CreateEyeProjection(CViewSetup& view, int eye);
	bool CaptureEyeNow( int eye, uint32 width, uint32 height );

	bool m_connected = false;
	bool m_hasReferencePose = false;
	bool m_renderSizeLogged = false;
	bool m_poseWaitFailedLogged = false;
	bool m_poseUnavailableLogged = false;
	bool m_bRenderingVREye = false;
	int m_currentEye = -1;
	float m_pose[12] = {};
	float m_referencePosition[3] = {};
	float m_referenceYaw = 0.0f;
	Vector m_cameraOrigin;
	QAngle m_cameraAngles;
	Vector m_headOrigin;
	QAngle m_headAngles;
	QAngle m_playspaceAngles = QAngle( 0.0f, 0.0f, 0.0f );
	matrix3x4_t m_headWorldMatrix;
	uint32 m_eyeWidth = 0;
	uint32 m_eyeHeight = 0;
	uint32 m_failedEyeWidth = 0;
	uint32 m_failedEyeHeight = 0;
	bool m_eyeTargetAllocationFailed = false;
	bool m_projectionFailureLogged[2] = {};
	bool m_captureFailureLogged[2] = {};
	bool m_mirrorFailureLogged = false;
	bool m_eyeTargetFailureLogged = false;
	bool m_poseDeltaLogHasBaseline = false;
	uint32 m_poseDeltaLogFrames = 0;
	QAngle m_poseDeltaPreviousAngles = QAngle( 0.0f, 0.0f, 0.0f );
	CViewSetup m_debugEyeViews[2];
	bool m_debugEyeViewValid[2] = {};

	EZ2VR_IsActiveFn m_isActive = nullptr;
	EZ2VR_GetRecommendedRenderTargetSizeFn m_getRecommendedRenderTargetSize = nullptr;
	EZ2VR_GetProjectionRawFn m_getProjectionRaw = nullptr;
	EZ2VR_GetEyeToHeadTransformFn m_getEyeToHeadTransform = nullptr;
	EZ2VR_GetHmdPoseFn m_getHmdPose = nullptr;
	EZ2VR_WaitGetPosesFn m_waitGetPoses = nullptr;
	EZ2VR_SetAutoSubmitBackbufferFn m_setAutoSubmitBackbuffer = nullptr;
	EZ2VR_GetLastErrorFn m_getLastError = nullptr;
	EZ2VR_CaptureActiveRTFn m_captureActiveRT = nullptr;
};

extern CVRManager g_EZ2VRManager;

#endif
#endif

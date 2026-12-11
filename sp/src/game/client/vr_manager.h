#ifdef EZ2_VR
#ifndef EZ2_VR_MANAGER_H
#define EZ2_VR_MANAGER_H

#include "ez2vr_bridge.h"
#include "engine/ivmodelinfo.h"
#include "view_shared.h"
#include "mathlib/mathlib.h"

class C_BaseAnimating;
class CUserCmd;
class ITexture;
class IMaterial;
class ICallQueue;
class IMatRenderContext;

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
	void Shutdown();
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
	void ApplyControllerInput(CUserCmd& cmd, float frameTime, bool active);
	bool SuppressMenuInput(CUserCmd& cmd) const;
	void UpdateMenuFrame();
	bool WantsSoftwareCursor() const { return m_menuOverlayMode != EZ2VR_MENU_HIDDEN; }
	void ClearMenuBackbuffer(IMatRenderContext& context) const;
	void DrawHandDebug();
	void ReleaseHandModels();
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
	bool IsMenuVisible() const;
	void SetMenuOverlayMode(EZ2VR_MenuMode mode);
	void ReleaseMenuClick();
	void UpdateHandModels();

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
	float m_locomotionYaw = 0.0f;
	float m_turnYaw = 0.0f;
	float m_appliedTurnYaw = 0.0f;
	bool m_hasTrackedView = false;
	bool m_gameplayInputActive = false;
	bool m_snapLatched = false;
	bool m_crouched = false;
	bool m_jumpHeld = false;
	bool m_crouchHeld = false;
	uint32 m_gameplayButtons = 0;
	EZ2VR_MenuMode m_menuOverlayMode = EZ2VR_MENU_HIDDEN;
	bool m_menuButtonHeld = false;
	bool m_menuClickHeld = false;
	bool m_blockFire = false;
	void* m_menuClickWindow = nullptr;
	int m_menuClickX = 0;
	int m_menuClickY = 0;
	bool m_pointerWarning = false;
	bool m_menuMouseEnabled = true;
	int m_menuPointerHit = 0;
	float m_menuPointerU = 0.0f;
	float m_menuPointerV = 0.0f;
	bool m_handValid[2] = {};
	matrix3x4_t m_handWorld[2];
	CHandle<C_BaseAnimating> m_handModels[2];
	CRefCountedModelIndex m_handModelIndex;
	CUtlString m_handModelName;
	bool m_handModelFailed = false;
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
	EZ2VR_GetControllerPoseFn m_getControllerPose = nullptr;
	EZ2VR_GetInputStateFn m_getInputState = nullptr;
	EZ2VR_SetMenuOverlayModeFn m_setMenuOverlayMode = nullptr;
	EZ2VR_MarkMenuBackbufferFn m_markMenuBackbuffer = nullptr;
	EZ2VR_GetMenuPointerFn m_getMenuPointer = nullptr;
	EZ2VR_WaitGetPosesFn m_waitGetPoses = nullptr;
	EZ2VR_SetAutoSubmitBackbufferFn m_setAutoSubmitBackbuffer = nullptr;
	EZ2VR_GetLastErrorFn m_getLastError = nullptr;
	EZ2VR_CaptureActiveRTFn m_captureActiveRT = nullptr;
};

extern CVRManager g_EZ2VRManager;

#endif
#endif

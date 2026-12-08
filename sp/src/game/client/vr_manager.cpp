#include "cbase.h"
#ifdef EZ2_VR
#include "vr_manager.h"
#include "baseclientrendertargets.h"

#include "materialsystem/imaterialsystem.h"
#include "materialsystem/itexture.h"
#include "mathlib/mathlib.h"
#include "mathlib/vmatrix.h"
#include "tier1/KeyValues.h"
#include "tier1/callqueue.h"

#pragma warning(push)
#pragma warning(disable: 4005)
#include <windows.h>
#pragma warning(pop)

#include <cmath>
#include <atomic>

namespace
{
	ConVar ez2vr_enabled("ez2vr_enabled", "1", FCVAR_ARCHIVE, "Enable EZ2 VR rendering and HMD tracking.");
	ConVar ez2vr_res_scale("ez2vr_res_scale", "0.75", FCVAR_ARCHIVE, "Scale the OpenVR eye render target size.", true, 0.5f, true, 1.5f);
	ConVar ez2vr_world_scale("ez2vr_world_scale", "39.3701", FCVAR_ARCHIVE, "Source inches per OpenVR meter.");
	ConVar ez2vr_use_offcenter("ez2vr_use_offcenter", "1", FCVAR_ARCHIVE, "Use the per-eye OpenVR off-center projection.");
	ConVar ez2vr_apply_hmd_pose("ez2vr_apply_hmd_pose", "1", FCVAR_ARCHIVE, "Apply HMD position and rotation to the player camera.");
	ConVar ez2vr_hide_fp_body("ez2vr_hide_fp_body", "1", FCVAR_ARCHIVE, "Hide the local first-person player body during VR eye rendering.");
	ConVar ez2vr_debug_clear("ez2vr_debug_clear", "0", FCVAR_CHEAT, "Clear eye RTs red/blue; 2 skips scene rendering.");
	ConVar ez2vr_desktop_mirror("ez2vr_desktop_mirror", "1", FCVAR_ARCHIVE, "Show the left-eye image on the desktop.");
	ConVar ez2vr_capture_queue_debug("ez2vr_capture_queue_debug", "0", FCVAR_ARCHIVE, "Log bounded VR eye capture queue ordering diagnostics.");
	std::atomic<uint32> s_captureQueueDebugLogCount(0);

	void LogCaptureQueueDiagnostic( bool enabled, const char* phase, int eye, uint32 frame, uint32 width, uint32 height, const char* result )
	{
		if ( !enabled
			|| s_captureQueueDebugLogCount.fetch_add( 1, std::memory_order_relaxed ) >= 64 )
			return;

		Msg( "[EZ2VR] capture-order frame=%u eye=%d phase=%s thread=%u size=%ux%u result=%s\n",
			frame, eye, phase, static_cast<uint32>( GetCurrentThreadId() ), width, height,
			result ? result : "-" );
	}

	void LogEyeQueueMarker( int eye, uint32 frame, EZ2VRCaptureQueueStage stage, bool logOrder )
	{
		const char* phase = "unknown";
		switch ( stage )
		{
			case EZ2VR_CAPTURE_QUEUE_EYE_BOUND:
				phase = "eye-target-bound";
				break;
			case EZ2VR_CAPTURE_QUEUE_SCENE_RENDERED:
				phase = "eye-scene-rendered";
				break;
			case EZ2VR_CAPTURE_QUEUE_CAPTURE_RETURNED:
				phase = "capture-returned";
				break;
			case EZ2VR_CAPTURE_QUEUE_TARGET_RESTORED:
				phase = "target-restored";
				break;
		}

		LogCaptureQueueDiagnostic( logOrder, phase, eye, frame, 0, 0, NULL );
	}

	float Maximum(float left, float right)
	{
		return left > right ? left : right;
	}

	float Minimum(float left, float right)
	{
		return left < right ? left : right;
	}

	uint32 Maximum(uint32 left, uint32 right)
	{
		return left > right ? left : right;
	}

	void ConvertOpenVRToSource(const float input[12], matrix3x4_t& output)
	{
		output[0][0] = input[10];
		output[0][1] = input[8];
		output[0][2] = -input[9];
		output[1][0] = input[2];
		output[1][1] = input[0];
		output[1][2] = -input[1];
		output[2][0] = -input[6];
		output[2][1] = -input[4];
		output[2][2] = input[5];
		const float scale = ez2vr_world_scale.GetFloat();
		output[0][3] = -input[2 * 4 + 3] * scale;
		output[1][3] = -input[0 * 4 + 3] * scale;
		output[2][3] = input[1 * 4 + 3] * scale;
	}
}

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
	m_getProjectionRaw = reinterpret_cast<EZ2VR_GetProjectionRawFn>(GetProcAddress(d3d9, "EZ2VR_GetProjectionRaw"));
	m_getEyeToHeadTransform =
		reinterpret_cast<EZ2VR_GetEyeToHeadTransformFn>(GetProcAddress(d3d9, "EZ2VR_GetEyeToHeadTransform"));
	m_getHmdPose = reinterpret_cast<EZ2VR_GetHmdPoseFn>(GetProcAddress(d3d9, "EZ2VR_GetHmdPose"));
	m_waitGetPoses = reinterpret_cast<EZ2VR_WaitGetPosesFn>(GetProcAddress(d3d9, "EZ2VR_WaitGetPoses"));
	m_setAutoSubmitBackbuffer =
		reinterpret_cast<EZ2VR_SetAutoSubmitBackbufferFn>(GetProcAddress(d3d9, "EZ2VR_SetAutoSubmitBackbuffer"));
	m_getLastError = reinterpret_cast<EZ2VR_GetLastErrorFn>(GetProcAddress(d3d9, "EZ2VR_GetLastError"));
	m_captureActiveRT = reinterpret_cast<EZ2VR_CaptureActiveRTFn>(GetProcAddress(d3d9, "EZ2VR_CaptureActiveRT"));

	m_connected = getBridgeVersion && m_isActive && m_getRecommendedRenderTargetSize
		&& m_getProjectionRaw && m_getEyeToHeadTransform && m_getHmdPose
		&& m_waitGetPoses && m_setAutoSubmitBackbuffer && m_getLastError && m_captureActiveRT
		&& getBridgeVersion() == EZ2VR_BRIDGE_VERSION;
	if (!m_connected || !m_isActive())
		return;

	uint32 width = 0;
	uint32 height = 0;
	m_getRecommendedRenderTargetSize(&width, &height);
	Msg("[EZ2VR] Bridge connected! Recommended per-eye RT: %ux%u\n", width, height);
	m_setAutoSubmitBackbuffer(1);
}

bool CVRManager::IsEnabled() const
{
	return m_connected && m_isActive && m_isActive() && ez2vr_enabled.GetBool();
}

bool CVRManager::IsStereoRenderActive()
{
	return IsEnabled() && !m_bRenderingVREye
		&& EnsureRenderTargets();
}

bool CVRManager::ShouldHideFirstPersonBody() const
{
	return IsEnabled() && m_bRenderingVREye && ez2vr_hide_fp_body.GetBool();
}

bool CVRManager::BeginEyeRender(int eye)
{
	if (m_bRenderingVREye || eye < 0 || eye > 1)
		return false;
	m_bRenderingVREye = true;
	m_currentEye = eye;
	return true;
}

void CVRManager::EndEyeRender()
{
	m_bRenderingVREye = false;
	m_currentEye = -1;
}

bool CVRManager::GetEyeRenderTargetSize(uint32& width, uint32& height) const
{
	width = 0;
	height = 0;
	if (!m_connected || !m_getRecommendedRenderTargetSize)
		return false;

	uint32 recommendedWidth = 0;
	uint32 recommendedHeight = 0;
	m_getRecommendedRenderTargetSize(&recommendedWidth, &recommendedHeight);
	if (!recommendedWidth || !recommendedHeight)
		return false;

	float scale = ez2vr_res_scale.GetFloat();
	scale = Maximum(0.5f, Minimum(scale, 1.5f));
	width = Maximum(1u, static_cast<uint32>(recommendedWidth * scale));
	height = Maximum(1u, static_cast<uint32>(recommendedHeight * scale));
	if (width > 2048 || height > 2048)
	{
		const float dimensionScale = Minimum(2048.0f / width, 2048.0f / height);
		width = Maximum(1u, static_cast<uint32>(width * dimensionScale));
		height = Maximum(1u, static_cast<uint32>(height * dimensionScale));
	}
	return true;
}

int CVRManager::GetDebugClearMode() const
{
	return ez2vr_debug_clear.GetInt() < 0 ? 0
		: ez2vr_debug_clear.GetInt() > 2 ? 2
		: ez2vr_debug_clear.GetInt();
}

bool CVRManager::EnsureRenderTargets()
{
	if (!IsEnabled())
		return false;

	uint32 width = 0;
	uint32 height = 0;
	if (!GetEyeRenderTargetSize(width, height))
		return false;

	ITexture* left = GetEyeTexture(0);
	ITexture* right = GetEyeTexture(1);
	if (left && right && !left->IsError() && !right->IsError()
		&& left->GetMappingWidth() == static_cast<int>(width)
		&& left->GetMappingHeight() == static_cast<int>(height)
		&& right->GetMappingWidth() == static_cast<int>(width)
		&& right->GetMappingHeight() == static_cast<int>(height)
		&& left->GetActualWidth() >= static_cast<int>(width)
		&& left->GetActualHeight() >= static_cast<int>(height)
		&& right->GetActualWidth() >= static_cast<int>(width)
		&& right->GetActualHeight() >= static_cast<int>(height))
	{
		m_eyeWidth = width;
		m_eyeHeight = height;
		m_eyeTargetFailureLogged = false;
		return true;
	}

	if (!m_eyeTargetFailureLogged)
	{
		Warning("[EZ2VR] Eye render targets unavailable: expected mapping=%ux%u, "
			"left=%s mapping=%dx%d actual=%dx%d, right=%s mapping=%dx%d actual=%dx%d.\n",
			width, height,
			!left ? "missing" : left->IsError() ? "error" : "valid",
			left ? left->GetMappingWidth() : 0, left ? left->GetMappingHeight() : 0,
			left ? left->GetActualWidth() : 0, left ? left->GetActualHeight() : 0,
			!right ? "missing" : right->IsError() ? "error" : "valid",
			right ? right->GetMappingWidth() : 0, right ? right->GetMappingHeight() : 0,
			right ? right->GetActualWidth() : 0, right ? right->GetActualHeight() : 0);
		m_eyeTargetFailureLogged = true;
	}
	return false;
}

ITexture* CVRManager::GetEyeTexture(int eye) const
{
	return eye >= 0 && eye <= 1
		? g_EZ2ClientRenderTargets.GetEZ2VREyeTexture(eye)
		: nullptr;
}


void CVRManager::ApplyTracking(CViewSetup& view)
{
	m_cameraOrigin = view.origin;
	m_cameraAngles = view.angles;
	m_headOrigin = view.origin;
	m_headAngles = view.angles;
	m_playspaceAngles = QAngle(0.0f, m_cameraAngles.y, 0.0f);
	AngleMatrix(view.angles, view.origin, m_headWorldMatrix);
	const bool posesReady = m_waitGetPoses && m_waitGetPoses() != 0;
	if (!posesReady && !m_poseWaitFailedLogged)
	{
		Warning("[EZ2VR] WaitGetPoses failed; this frame's OpenVR submission will be skipped.\n");
		m_poseWaitFailedLogged = true;
	}
	else if (posesReady)
	{
		m_poseWaitFailedLogged = false;
	}
	if (!ez2vr_apply_hmd_pose.GetBool())
		return;

	int validPose = 0;
	if (!ReadPose(m_pose, validPose) || validPose == 0)
	{
		if (!m_poseUnavailableLogged)
		{
			Warning("[EZ2VR] No valid HMD pose (WaitGetPoses=%d, pose query valid=%d); "
				"using the player camera until tracking becomes available.\n",
				posesReady ? 1 : 0, validPose);
			m_poseUnavailableLogged = true;
		}
		return;
	}
	m_poseUnavailableLogged = false;

	matrix3x4_t sourcePose;
	ConvertOpenVRToSource(m_pose, sourcePose);
	QAngle sourcePoseAngles;
	MatrixAngles(sourcePose, sourcePoseAngles);
	if (m_poseDeltaLogFrames)
	{
		if (!m_poseDeltaLogHasBaseline)
		{
			m_poseDeltaPreviousAngles = sourcePoseAngles;
			m_poseDeltaLogHasBaseline = true;
			Msg("[EZ2VR] Pose delta logging started; rotate left for +yaw, look up for -pitch, tilt right for +roll.\n");
		}
		else
		{
			const float deltaPitch = AngleDiff( sourcePoseAngles.x, m_poseDeltaPreviousAngles.x );
			const float deltaYaw = AngleDiff( sourcePoseAngles.y, m_poseDeltaPreviousAngles.y );
			const float deltaRoll = AngleDiff( sourcePoseAngles.z, m_poseDeltaPreviousAngles.z );
			if (fabsf(deltaPitch) >= 0.05f || fabsf(deltaYaw) >= 0.05f || fabsf(deltaRoll) >= 0.05f)
			{
				Msg("[EZ2VR] Pose delta (Source degrees): yaw=%+.3f pitch=%+.3f roll=%+.3f\n",
					deltaYaw, deltaPitch, deltaRoll);
			}
			m_poseDeltaPreviousAngles = sourcePoseAngles;
		}
		if (--m_poseDeltaLogFrames == 0)
		{
			m_poseDeltaLogHasBaseline = false;
			Msg("[EZ2VR] Pose delta logging complete.\n");
		}
	}
	if (!m_hasReferencePose)
	{
		m_referencePosition[0] = sourcePose[0][3];
		m_referencePosition[1] = sourcePose[1][3];
		m_referencePosition[2] = sourcePose[2][3];
		QAngle poseAngles;
		MatrixAngles(sourcePose, poseAngles);
		m_referenceYaw = poseAngles.y;
		m_hasReferencePose = true;
	}

	matrix3x4_t referenceYawMatrix;
	AngleMatrix(QAngle(0.0f, m_referenceYaw, 0.0f),
		Vector(m_referencePosition[0], m_referencePosition[1], m_referencePosition[2]),
		referenceYawMatrix);
	matrix3x4_t worldToReference;
	MatrixInvert(referenceYawMatrix, worldToReference);
	matrix3x4_t matHmdRelative;
	ConcatTransforms(worldToReference, sourcePose, matHmdRelative);

	matrix3x4_t matPlayspace;
	AngleMatrix(m_playspaceAngles, m_cameraOrigin, matPlayspace);
	ConcatTransforms(matPlayspace, matHmdRelative, m_headWorldMatrix);
	MatrixAngles(m_headWorldMatrix, m_headAngles, m_headOrigin);
	view.origin = m_headOrigin;
	view.angles = m_headAngles;
}

bool CVRManager::ConfigureEyeView(CViewSetup& view, int eye)
{
	if (eye < 0 || eye > 1 || !EnsureRenderTargets())
		return false;

	if (ez2vr_apply_hmd_pose.GetBool())
	{
		float eyeToHead[12] = {};
		if (!m_getEyeToHeadTransform(eye, eyeToHead))
			return false;

		matrix3x4_t eyeMatrix;
		ConvertOpenVRToSource(eyeToHead, eyeMatrix);
		matrix3x4_t worldFromEye;
		ConcatTransforms(m_headWorldMatrix, eyeMatrix, worldFromEye);
		MatrixAngles(worldFromEye, view.angles, view.origin);
	}
	else
	{
		view.origin = m_cameraOrigin;
		view.angles = m_cameraAngles;
		view.origin.y += eye == 0 ? 1.25f : -1.25f;
	}

	view.x = 0;
	view.y = 0;
	view.width = m_eyeWidth;
	view.height = m_eyeHeight;
	view.m_nUnscaledX = 0;
	view.m_nUnscaledY = 0;
	view.m_nUnscaledWidth = m_eyeWidth;
	view.m_nUnscaledHeight = m_eyeHeight;
	view.m_flAspectRatio = static_cast<float>(m_eyeWidth) / m_eyeHeight;
	view.m_eStereoEye = STEREO_EYE_MONO;
	const bool configured = CreateEyeProjection(view, eye);
	m_debugEyeViews[eye] = view;
	m_debugEyeViewValid[eye] = configured;
	return configured;
}

bool CVRManager::CreateEyeProjection(CViewSetup& view, int eye)
{
	if (view.zNear <= 0.0f || view.zFar <= view.zNear)
		return false;

	if (!ez2vr_use_offcenter.GetBool())
	{
		view.fov = 90.0f;
		view.m_flAspectRatio = static_cast<float>(m_eyeWidth) / m_eyeHeight;
		view.m_bOffCenter = false;
		view.m_flOffCenterLeft = 0.0f;
		view.m_flOffCenterRight = 0.0f;
		view.m_flOffCenterTop = 0.0f;
		view.m_flOffCenterBottom = 0.0f;
		view.m_bViewToProjectionOverride = false;
		return true;
	}

	float left = 0.0f;
	float right = 0.0f;
	float top = 0.0f;
	float bottom = 0.0f;
	const bool queried = m_getProjectionRaw(eye, &left, &right, &top, &bottom) != 0;
	if (!queried || !std::isfinite(left) || !std::isfinite(right)
		|| !std::isfinite(top) || !std::isfinite(bottom)
		|| left >= right || top >= 0.0f || bottom <= 0.0f
		|| top >= bottom || fabsf(top - bottom) <= 1e-4f)
	{
		if (!m_projectionFailureLogged[eye])
		{
			Warning("[EZ2VR] Invalid OpenVR projection tangents for eye %d (query=%d raw left=%.9g right=%.9g top=%.9g bottom=%.9g).\n",
				eye, queried ? 1 : 0, left, right, top, bottom);
			m_projectionFailureLogged[eye] = true;
		}
		return false;
	}

	// OpenVR names the Y-down bounds in reversed order: raw bottom is Source top,
	// and raw top is Source bottom.
	const float topSource = bottom;
	const float bottomSource = top;
	const float maxX = Maximum(fabsf(left), fabsf(right));
	const float maxY = Maximum(fabsf(top), fabsf(bottom));
	if (maxX <= 0.0f || maxY <= 0.0f)
		return false;

	// MatrixBuildPerspectiveOffCenterX treats tan(fov / 2) as the full tangent span.
	view.fov = RAD2DEG(2.0f * atanf(2.0f * maxX));
	view.m_flAspectRatio = maxX / maxY;
	view.m_bOffCenter = true;
	view.m_flOffCenterLeft = (left + maxX) / (2.0f * maxX);
	view.m_flOffCenterRight = (right + maxX) / (2.0f * maxX);
	view.m_flOffCenterBottom = (bottomSource + maxY) / (2.0f * maxY);
	view.m_flOffCenterTop = (topSource + maxY) / (2.0f * maxY);
	view.m_bViewToProjectionOverride = true;
	MatrixBuildPerspectiveOffCenterX(
		view.m_ViewToProjection, view.fov, view.m_flAspectRatio,
		view.zNear, view.zFar, view.m_flOffCenterBottom,
		view.m_flOffCenterTop, view.m_flOffCenterLeft, view.m_flOffCenterRight);
	return true;
}

bool CVRManager::CaptureEye( int eye, ICallQueue* callQueue, uint32 width, uint32 height, uint32 frame )
{
	if ( eye < 0 || eye > 1 || !width || !height || !m_captureActiveRT )
		return false;

	if ( callQueue )
	{
		const bool logOrder = ez2vr_capture_queue_debug.GetBool();
		LogCaptureQueueDiagnostic( logOrder, "capture-enqueued", eye, frame, width, height, NULL );
		callQueue->QueueCall( m_captureActiveRT, eye, width, height );
		return true;
	}

	const bool logOrder = ez2vr_capture_queue_debug.GetBool();
	LogCaptureQueueDiagnostic( logOrder, "capture-direct-start", eye, frame, width, height, NULL );
	const bool captured = CaptureEyeNow( eye, width, height );
	LogCaptureQueueDiagnostic( logOrder, "capture-direct-complete", eye, frame, width, height,
		captured ? "ok" : "failed" );
	return captured;
}

bool CVRManager::CaptureEyeNow( int eye, uint32 width, uint32 height )
{
	const bool captured = m_captureActiveRT
		&& m_captureActiveRT( eye, width, height ) != 0;
	if (!captured && eye >= 0 && eye <= 1 && !m_captureFailureLogged[eye])
	{
		Warning("[EZ2VR] Failed to capture active eye render target %d; DXVK will retain its last complete stereo pair.\n", eye);
		m_captureFailureLogged[eye] = true;
	}
	return captured;
}

void CVRManager::QueueEyeQueueMarker( ICallQueue* callQueue, int eye, uint32 frame, EZ2VRCaptureQueueStage stage )
{
	const bool logOrder = ez2vr_capture_queue_debug.GetBool();
	if ( callQueue && logOrder )
		callQueue->QueueCall( LogEyeQueueMarker, eye, frame, stage, logOrder );
}

void CVRManager::DrawDesktopMirror()
{
	if (!ez2vr_desktop_mirror.GetBool())
		return;

	if (!EnsureRenderTargets())
	{
		if (!m_mirrorFailureLogged)
		{
			Warning("[EZ2VR] Desktop mirror skipped because an eye render target is unavailable.\n");
			m_mirrorFailureLogged = true;
		}
		return;
	}

	CMatRenderContextPtr context(materials);
	int backBufferWidth = 0;
	int backBufferHeight = 0;
	materials->GetBackBufferDimensions(backBufferWidth, backBufferHeight);
	if (backBufferWidth <= 0 || backBufferHeight <= 0)
		return;
	context->SetRenderTarget(NULL);
	context->Viewport(0, 0, backBufferWidth, backBufferHeight);
	ITexture* left = GetEyeTexture(0);
	IMaterial* mirror = g_EZ2ClientRenderTargets.GetEZ2VRMirrorMaterial();
	if (!left || left->IsError() || !mirror)
	{
		if (!m_mirrorFailureLogged)
		{
			Warning("[EZ2VR] Desktop mirror skipped because its texture, material, or backbuffer is invalid.\n");
			m_mirrorFailureLogged = true;
		}
		return;
	}

	const int sourceWidth = left->GetMappingWidth();
	const int sourceHeight = left->GetMappingHeight();
	const int textureWidth = left->GetActualWidth();
	const int textureHeight = left->GetActualHeight();
	context->DrawScreenSpaceRectangle(mirror,
		0, 0, backBufferWidth, backBufferHeight,
		0, 0, sourceWidth - 1, sourceHeight - 1,
		textureWidth, textureHeight);
}

void CVRManager::StartPoseDeltaLogging()
{
	m_poseDeltaLogFrames = 1200;
	m_poseDeltaLogHasBaseline = false;
	Msg("[EZ2VR] Pose delta logging armed for up to 1200 valid tracking frames.\n");
}

void CVRManager::ResetMapDiagnostics()
{
	m_renderSizeLogged = false;
}

void CVRManager::LogRenderTargetInfo(const CViewSetup& view)
{
	if (m_renderSizeLogged)
		return;

	int backBufferWidth = 0;
	int backBufferHeight = 0;
	materials->GetBackBufferDimensions(backBufferWidth, backBufferHeight);
	ITexture* left = GetEyeTexture(0);
	ITexture* right = GetEyeTexture(1);
	ITexture* fullFrame = materials->FindTexture(
		"_rt_FullFrameFB", TEXTURE_GROUP_RENDER_TARGET, false);
	Msg("[EZ2VR] Map render sizes: backbuffer=%dx%d, RenderView=%dx%d at (%d,%d), "
		"eye-left mapping=%dx%d actual=%dx%d, eye-right mapping=%dx%d actual=%dx%d, ",
		backBufferWidth, backBufferHeight, view.width, view.height, view.x, view.y,
		left && !left->IsError() ? left->GetMappingWidth() : 0,
		left && !left->IsError() ? left->GetMappingHeight() : 0,
		left && !left->IsError() ? left->GetActualWidth() : 0,
		left && !left->IsError() ? left->GetActualHeight() : 0,
		right && !right->IsError() ? right->GetMappingWidth() : 0,
		right && !right->IsError() ? right->GetMappingHeight() : 0,
		right && !right->IsError() ? right->GetActualWidth() : 0,
		right && !right->IsError() ? right->GetActualHeight() : 0);
	if (fullFrame && !fullFrame->IsError())
		Msg("_rt_FullFrameFB mapping=%dx%d actual=%dx%d\n",
			fullFrame->GetMappingWidth(), fullFrame->GetMappingHeight(),
			fullFrame->GetActualWidth(), fullFrame->GetActualHeight());
	else
		Msg("_rt_FullFrameFB not found\n");
	m_renderSizeLogged = true;
}

bool CVRManager::ReadPose(float pose[12], int& valid) const
{
	valid = 0;
	return m_getHmdPose && m_getHmdPose(pose, &valid) != 0;
}

void CVRManager::Recenter()
{
	float pose[12] = {};
	int valid = 0;
	if (!ReadPose(pose, valid) || !valid)
	{
		Warning("[EZ2VR] Cannot recenter without a valid HMD pose.\n");
		return;
	}

	matrix3x4_t sourcePose;
	ConvertOpenVRToSource(pose, sourcePose);
	QAngle poseAngles;
	Vector posePosition;
	MatrixAngles(sourcePose, poseAngles, posePosition);
	if (!m_hasReferencePose)
	{
		m_referencePosition[2] = posePosition.z;
		m_hasReferencePose = true;
	}
	m_referencePosition[0] = posePosition.x;
	m_referencePosition[1] = posePosition.y;
	m_referenceYaw = poseAngles.y;
	Msg("[EZ2VR] Recentered HMD to current view yaw.\n");
}

void CVRManager::DebugPose() const
{
	for (int eye = 0; eye < 2; ++eye)
	{
		if (!m_debugEyeViewValid[eye])
		{
			Msg("[EZ2VR] eyeView[%d]: no successfully configured eye view yet.\n", eye);
			continue;
		}

		const CViewSetup& eyeView = m_debugEyeViews[eye];
		Msg("[EZ2VR] eyeView[%d] origin=(%.9g, %.9g, %.9g) angles=(%.9g, %.9g, %.9g) "
			"zNear=%.9g zFar=%.9g m_bOffCenter=%d "
			"m_flOffCenterLeft=%.9g m_flOffCenterRight=%.9g "
			"m_flOffCenterTop=%.9g m_flOffCenterBottom=%.9g\n",
			eye, eyeView.origin.x, eyeView.origin.y, eyeView.origin.z,
			eyeView.angles.x, eyeView.angles.y, eyeView.angles.z,
			eyeView.zNear, eyeView.zFar, eyeView.m_bOffCenter ? 1 : 0,
			eyeView.m_flOffCenterLeft, eyeView.m_flOffCenterRight,
			eyeView.m_flOffCenterTop, eyeView.m_flOffCenterBottom);
	}

	if (m_debugEyeViewValid[0] && m_debugEyeViewValid[1])
	{
		Vector camForward, camRight, camUp;
		AngleVectors(m_headAngles, &camForward, &camRight, &camUp);
		const Vector eyeBaseline = m_debugEyeViews[1].origin - m_debugEyeViews[0].origin;
		Msg("[EZ2VR] Stereo baseline rightEye-leftEye=(%.4f, %.4f, %.4f) "
			"camRight=(%.4f, %.4f, %.4f) dot=%.4f inches (expected positive, about +2.5)\n",
			eyeBaseline.x, eyeBaseline.y, eyeBaseline.z,
			camRight.x, camRight.y, camRight.z,
			DotProduct(eyeBaseline, camRight));
	}

	if (m_getEyeToHeadTransform)
	{
		for (int eye = 0; eye < 2; ++eye)
		{
			float eyeToHead[12] = {};
			if (m_getEyeToHeadTransform(eye, eyeToHead))
			{
				matrix3x4_t sourceEye;
				ConvertOpenVRToSource(eyeToHead, sourceEye);
				QAngle eyeAngles;
				MatrixAngles(sourceEye, eyeAngles);
				Msg("[EZ2VR] Eye transform eye=%d OpenVR-x=%.6f m Source-offset=(%.4f, %.4f, %.4f) in "
					"Source angles=(%.4f, %.4f, %.4f)\n",
					eye, eyeToHead[3], sourceEye[0][3], sourceEye[1][3], sourceEye[2][3],
					eyeAngles.x, eyeAngles.y, eyeAngles.z);
			}
		}
	}

	if (m_getProjectionRaw)
	{
		for (int eye = 0; eye < 2; ++eye)
		{
			float left = 0.0f;
			float right = 0.0f;
			float top = 0.0f;
			float bottom = 0.0f;
			const int queried = m_getProjectionRaw(eye, &left, &right, &top, &bottom);
			if (m_debugEyeViewValid[eye])
			{
				const CViewSetup& eyeView = m_debugEyeViews[eye];
				Msg("[EZ2VR] Projection eye %d query=%d raw(l=%.9g r=%.9g t=%.9g b=%.9g) "
					"CViewSetup(l=%.9g r=%.9g t=%.9g b=%.9g)\n",
					eye, queried, left, right, top, bottom,
					eyeView.m_flOffCenterLeft, eyeView.m_flOffCenterRight,
					eyeView.m_flOffCenterTop, eyeView.m_flOffCenterBottom);
			}
			else
			{
				Msg("[EZ2VR] Projection eye %d query=%d raw(l=%.9g r=%.9g t=%.9g b=%.9g) "
					"CViewSetup bounds unavailable\n",
					eye, queried, left, right, top, bottom);
			}
		}
	}

	float pose[12] = {};
	int valid = 0;
	if (!ReadPose(pose, valid))
	{
		Warning("[EZ2VR] HMD pose query failed.\n");
		return;
	}

	matrix3x4_t sourcePose;
	ConvertOpenVRToSource(pose, sourcePose);
	QAngle sourceAngles;
	Vector sourcePosition;
	MatrixAngles(sourcePose, sourceAngles, sourcePosition);
	const float fwdVrX = -pose[2];
	const float fwdVrY = -pose[6];
	const float fwdVrZ = -pose[10];
	const float upVrX = pose[1];
	const float upVrY = pose[5];
	const float upVrZ = pose[9];
	const float physicalPitch = RAD2DEG(asinf(Maximum(-1.0f, Minimum(fwdVrY, 1.0f))));
	Msg("[EZ2VR] HMD raw fwd_vr=(%.6f, %.6f, %.6f) up_vr=(%.6f, %.6f, %.6f) "
		"physicalPitch=%.4f deg; hmdAngles=(%.4f, %.4f, %.4f) "
		"playspaceAngles=(%.4f, %.4f, %.4f)\n",
		fwdVrX, fwdVrY, fwdVrZ, upVrX, upVrY, upVrZ, physicalPitch,
		sourceAngles.x, sourceAngles.y, sourceAngles.z,
		m_playspaceAngles.x, m_playspaceAngles.y, m_playspaceAngles.z);
	Msg("[EZ2VR] Pose valid=%d raw pos=(%.4f, %.4f, %.4f) raw rot=[%.4f %.4f %.4f; %.4f %.4f %.4f; %.4f %.4f %.4f] "
		"Source pos=(%.2f, %.2f, %.2f)\n",
		valid, pose[3], pose[7], pose[11],
		pose[0], pose[1], pose[2], pose[4], pose[5], pose[6], pose[8], pose[9], pose[10],
		sourcePosition.x, sourcePosition.y, sourcePosition.z);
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

CON_COMMAND(ez2vr_recenter, "Recenter the EZ2 VR HMD playspace")
{
	g_EZ2VRManager.Recenter();
}

CON_COMMAND(ez2vr_debug_pose, "Print the raw OpenVR and converted Source HMD pose")
{
	g_EZ2VRManager.DebugPose();
}

CON_COMMAND(ez2vr_log_pose_delta, "Log converted HMD yaw, pitch, and roll deltas")
{
	g_EZ2VRManager.StartPoseDeltaLogging();
}
#endif

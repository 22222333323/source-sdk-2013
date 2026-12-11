#include "cbase.h"
#ifdef EZ2_VR
#include "vr_manager.h"
#include "baseclientrendertargets.h"
#include "cdll_client_int.h"
#include "ienginevgui.h"
#include "filesystem.h"
#include "in_buttons.h"
#include "iinput.h"
#include "model_types.h"
#include "tier2/renderutils.h"
#include "usercmd.h"
#include "vgui/IInput.h"
#include "vgui/ISurface.h"
#include "vgui_controls/Controls.h"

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

extern ConVar cl_forwardspeed;

namespace
{
	ConVar ez2vr_enabled("ez2vr_enabled", "1", FCVAR_ARCHIVE, "Enable EZ2 VR rendering and HMD tracking.");
	ConVar ez2vr_res_scale("ez2vr_res_scale", "0.55", FCVAR_ARCHIVE, "Scale the OpenVR eye render target size (aspect-preserving 1600-pixel cap).", true, 0.5f, true, 1.5f);
	ConVar ez2vr_world_scale("ez2vr_world_scale", "39.3701", FCVAR_ARCHIVE, "Source inches per OpenVR meter.");
	ConVar ez2vr_use_offcenter("ez2vr_use_offcenter", "1", FCVAR_ARCHIVE, "Use the per-eye OpenVR off-center projection.");
	ConVar ez2vr_apply_hmd_pose("ez2vr_apply_hmd_pose", "1", FCVAR_ARCHIVE, "Apply HMD position and rotation to the player camera.");
	ConVar ez2vr_hide_fp_body("ez2vr_hide_fp_body", "1", FCVAR_ARCHIVE, "Hide the local first-person player body during VR eye rendering.");
	ConVar ez2vr_debug_clear("ez2vr_debug_clear", "0", FCVAR_CHEAT, "Clear eye RTs red/blue; 2 skips scene rendering.");
	ConVar ez2vr_desktop_mirror("ez2vr_desktop_mirror", "1", FCVAR_ARCHIVE, "Show the left-eye image on the desktop.");
	ConVar ez2vr_capture_queue_debug("ez2vr_capture_queue_debug", "0", FCVAR_ARCHIVE, "Log bounded VR eye capture queue ordering diagnostics.");
	ConVar ez2vr_move_mode("ez2vr_move_mode", "0", FCVAR_ARCHIVE, "VR movement relative to HMD (0) or left controller (1).");
	ConVar ez2vr_turn_mode("ez2vr_turn_mode", "0", FCVAR_ARCHIVE, "VR snap turn (0) or smooth turn (1).");
	ConVar ez2vr_snap_turn_angle("ez2vr_snap_turn_angle", "45.0", FCVAR_ARCHIVE, "Degrees per VR snap turn.", true, 0.0f, true, 180.0f);
	ConVar ez2vr_smooth_turn_speed("ez2vr_smooth_turn_speed", "120.0", FCVAR_ARCHIVE, "VR smooth turn speed in degrees per second.", true, 0.0f, false, 0.0f);
	ConVar ez2vr_stick_deadzone("ez2vr_stick_deadzone", "0.2", FCVAR_ARCHIVE, "VR stick deadzone.", true, 0.0f, true, 0.6f);
	ConVar ez2vr_menu_3d("ez2vr_menu_3d", "1", FCVAR_ARCHIVE, "Show the game menu in an interactive SteamVR overlay.");
	ConVar ez2vr_menu_transparent("ez2vr_menu_transparent", "1", FCVAR_ARCHIVE, "Show the stereo scene around the floating menu UI.");
	ConVar ez2vr_hand_debug("ez2vr_hand_debug", "1", FCVAR_ARCHIVE, "Draw both tracked hands in the VR stereo scene.");
	ConVar ez2vr_hand_debug_model("ez2vr_hand_debug_model", "models/weapons/w_pistol.mdl", FCVAR_ARCHIVE, "Studio model for tracked hands; empty uses a box.");
	ConVar ez2vr_hand_debug_scale("ez2vr_hand_debug_scale", "1.0", FCVAR_ARCHIVE, "Scale of the VR debug model.", true, 0.01f, true, 10.0f);
	std::atomic<uint32> s_captureQueueDebugLogCount(0);

	bool IsMainMenu()
	{
		return !engine->IsInGame() || engine->IsLevelMainMenuBackground();
	}

	bool HasWorldScene()
	{
		return !engine->IsDrawingLoadingImage()
			&& (engine->IsInGame() || engine->IsLevelMainMenuBackground());
	}

	HWND GetGameWindow()
	{
		HWND window = static_cast<HWND>(vgui::input()->GetIMEWindow());
		if (window)
			window = GetAncestor(window, GA_ROOT);
		DWORD processId = 0;
		if (window && GetWindowThreadProcessId(window, &processId) && processId == GetCurrentProcessId())
			return window;
		window = nullptr;
		EnumWindows([](HWND candidate, LPARAM data) -> BOOL {
			DWORD processId = 0;
			char windowClass[32] = {};
			if (GetWindowThreadProcessId(candidate, &processId) && processId == GetCurrentProcessId()
				&& IsWindowVisible(candidate) && GetClassNameA(candidate, windowClass, sizeof(windowClass))
				&& !Q_stricmp(windowClass, "Valve001"))
			{
				*reinterpret_cast<HWND*>(data) = candidate;
				return FALSE;
			}
			return TRUE;
		}, reinterpret_cast<LPARAM>(&window));
		return window;
	}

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
	m_getControllerPose = reinterpret_cast<EZ2VR_GetControllerPoseFn>(GetProcAddress(d3d9, "EZ2VR_GetControllerPose"));
	m_getInputState = reinterpret_cast<EZ2VR_GetInputStateFn>(GetProcAddress(d3d9, "EZ2VR_GetInputState"));
	m_setMenuOverlayMode = reinterpret_cast<EZ2VR_SetMenuOverlayModeFn>(GetProcAddress(d3d9, "EZ2VR_SetMenuOverlayMode"));
	m_markMenuBackbuffer = reinterpret_cast<EZ2VR_MarkMenuBackbufferFn>(GetProcAddress(d3d9, "EZ2VR_MarkMenuBackbuffer"));
	m_getMenuPointer = reinterpret_cast<EZ2VR_GetMenuPointerFn>(GetProcAddress(d3d9, "EZ2VR_GetMenuPointer"));
	m_waitGetPoses = reinterpret_cast<EZ2VR_WaitGetPosesFn>(GetProcAddress(d3d9, "EZ2VR_WaitGetPoses"));
	m_setAutoSubmitBackbuffer =
		reinterpret_cast<EZ2VR_SetAutoSubmitBackbufferFn>(GetProcAddress(d3d9, "EZ2VR_SetAutoSubmitBackbuffer"));
	m_getLastError = reinterpret_cast<EZ2VR_GetLastErrorFn>(GetProcAddress(d3d9, "EZ2VR_GetLastError"));
	m_captureActiveRT = reinterpret_cast<EZ2VR_CaptureActiveRTFn>(GetProcAddress(d3d9, "EZ2VR_CaptureActiveRT"));

	const uint32 bridgeVersion = getBridgeVersion ? getBridgeVersion() : 0;
	m_connected = bridgeVersion == EZ2VR_BRIDGE_VERSION && m_isActive && m_getRecommendedRenderTargetSize
		&& m_getProjectionRaw && m_getEyeToHeadTransform && m_getHmdPose
		&& m_getControllerPose && m_getInputState && m_setMenuOverlayMode && m_markMenuBackbuffer && m_getMenuPointer
		&& m_waitGetPoses && m_setAutoSubmitBackbuffer && m_getLastError && m_captureActiveRT;
	if (!m_connected)
	{
		if (getBridgeVersion)
			Warning("[EZ2VR] Incompatible d3d9.dll bridge (reported version %u, expected %u and all required exports); VR frame submission not enabled.\n",
				bridgeVersion, EZ2VR_BRIDGE_VERSION);
		return;
	}
	const bool autoBackbuffer = ez2vr_enabled.GetBool();
	m_setAutoSubmitBackbuffer(autoBackbuffer ? 1 : 0);
	if (!m_isActive())
		return;

	uint32 width = 0;
	uint32 height = 0;
	m_getRecommendedRenderTargetSize(&width, &height);
	Msg("[EZ2VR] Bridge connected! Recommended per-eye RT: %ux%u (bridge v%u; auto backbuffer fallback %s)\n",
		width, height, bridgeVersion, autoBackbuffer ? "enabled" : "disabled");
}

bool CVRManager::IsEnabled() const
{
	return m_connected && m_isActive && m_isActive() && ez2vr_enabled.GetBool();
}

bool CVRManager::IsMenuVisible() const
{
	return IsMainMenu() || engine->IsDrawingLoadingImage() || (enginevgui && enginevgui->IsGameUIVisible());
}

void CVRManager::ClearMenuBackbuffer(IMatRenderContext& context) const
{
	const bool keyed = m_menuOverlayMode == EZ2VR_MENU_SCENE_KEYED;
	const int key = keyed ? EZ2VR_MENU_KEY_RB : 0;
	context.ClearColor4ub(key, 0, key, 255);
	context.ClearBuffers(true, false, false);
	// Match the clear to its Present, not the main thread's latest GameUI state.
	if (ICallQueue* queue = context.GetCallQueue())
		queue->QueueCall(m_markMenuBackbuffer, keyed ? 1 : 0);
	else
		m_markMenuBackbuffer(keyed ? 1 : 0);
}

void CVRManager::SetMenuOverlayMode(EZ2VR_MenuMode mode)
{
	const bool wasActive = WantsSoftwareCursor();
	m_menuOverlayMode = mode;
	m_setMenuOverlayMode(mode, 0);
	const bool active = WantsSoftwareCursor();
	if (active == wasActive)
		return;

	ConVarRef mouseEnabled("cl_mouseenable");
	if (active)
	{
		m_menuMouseEnabled = mouseEnabled.GetBool();
		mouseEnabled.SetValue(0);
	}
	else
		mouseEnabled.SetValue(m_menuMouseEnabled ? 1 : 0);
	ConVarRef softwareCursor("cl_software_cursor");
	vgui::surface()->SetSoftwareCursor(active || (softwareCursor.IsValid() && softwareCursor.GetBool()));
}

void CVRManager::ReleaseMenuClick()
{
	HWND window = static_cast<HWND>(m_menuClickWindow);
	if (!window)
		return;
	INPUT release = {};
	release.type = INPUT_MOUSE;
	release.mi.dwFlags = MOUSEEVENTF_LEFTUP;
	if (SendInput(1, &release, sizeof(release)) == 1)
	{
		m_menuClickWindow = nullptr;
		input->ClearInputButton(IN_ATTACK);
	}
	else
		Warning("[EZ2VR] Could not release the menu mouse button (Win32 %lu).\n", GetLastError());
}

void CVRManager::UpdateMenuFrame()
{
	if (!m_connected)
		return;

	m_setAutoSubmitBackbuffer(ez2vr_enabled.GetBool() ? 1 : 0);
	const bool enabled = IsEnabled();
	const bool wasMenuVisible = enabled && IsMenuVisible();
	EZ2VR_InputState state = {};
	if (enabled)
		m_getInputState(&state);

	const bool menuHeld = state.inputActive && (state.buttons & EZ2VR_MENU);
	const bool toggleMenu = menuHeld && !m_menuButtonHeld && !IsMainMenu() && HasWorldScene();
	if (state.inputActive || !enabled)
		m_menuButtonHeld = menuHeld;
	if (toggleMenu)
		engine->ExecuteClientCmd(wasMenuVisible ? "gameui_hide" : "gameui_activate");

	const bool menuVisible = enabled && IsMenuVisible();
	const bool overlayActive = menuVisible && ez2vr_menu_3d.GetBool();
	const bool triggerHeld = state.inputActive && (state.buttons & (EZ2VR_MENU_CLICK | EZ2VR_FIRE));
	const bool triggerPressed = triggerHeld && !m_menuClickHeld;
	m_menuClickHeld = triggerHeld;
	if (state.inputActive && (!triggerHeld || menuVisible || wasMenuVisible))
		m_blockFire = triggerHeld;
	if (!enabled)
		m_blockFire = false;
	if (menuVisible || wasMenuVisible || !enabled || !state.inputActive)
		m_gameplayInputActive = false;

	const bool openingOverlay = overlayActive && !WantsSoftwareCursor();
	const EZ2VR_MenuMode mode = !overlayActive ? EZ2VR_MENU_HIDDEN
		: !HasWorldScene() ? EZ2VR_MENU_NO_SCENE
		: ez2vr_menu_transparent.GetBool() ? EZ2VR_MENU_SCENE_KEYED : EZ2VR_MENU_SCENE_OPAQUE;
	SetMenuOverlayMode(mode);

	m_menuPointerHit = 0;
	m_menuPointerU = m_menuPointerV = 0.0f;
	HWND window = overlayActive ? GetGameWindow() : nullptr;
	if (openingOverlay && window && GetForegroundWindow() != window)
	{
		if (IsIconic(window))
			ShowWindow(window, SW_RESTORE);
		if (!SetForegroundWindow(window))
			Warning("[EZ2VR] Windows refused menu focus; focus the game window to interact.\n");
	}
	if (window && GetForegroundWindow() != window)
		window = nullptr;
	if (m_menuClickWindow && window != m_menuClickWindow)
		ReleaseMenuClick();
	if (!window)
		return;

	input->DeactivateMouse();
	vgui::surface()->UnlockCursor();
	int hit = 0;
	float u = 0.0f, v = 0.0f, distance = 0.0f;
	RECT rect;
	if (!m_getMenuPointer(&hit, &u, &v, &distance))
	{
		Warning("[EZ2VR] Menu pointer query failed.\n");
		ReleaseMenuClick();
		return;
	}
	m_menuPointerHit = hit;
	m_menuPointerU = u;
	m_menuPointerV = v;
	if (hit && GetClientRect(window, &rect) && rect.right > 0 && rect.bottom > 0)
	{
		const int x = MIN(static_cast<int>(u * rect.right), rect.right - 1);
		const int y = MIN(static_cast<int>(v * rect.bottom), rect.bottom - 1);
		POINT cursor = { x, y };
		if (ClientToScreen(window, &cursor) &&
			GetAncestor(WindowFromPoint(cursor), GA_ROOT) == window)
		{
			m_menuClickX = x;
			m_menuClickY = y;
			const int desktopX = GetSystemMetrics(SM_XVIRTUALSCREEN);
			const int desktopY = GetSystemMetrics(SM_YVIRTUALSCREEN);
			const int desktopW = GetSystemMetrics(SM_CXVIRTUALSCREEN);
			const int desktopH = GetSystemMetrics(SM_CYVIRTUALSCREEN);
			INPUT events[2] = {};
			events[0].type = INPUT_MOUSE;
			events[0].mi.dx = static_cast<LONG>((cursor.x - desktopX) * 65535.0 / MAX(1, desktopW - 1));
			events[0].mi.dy = static_cast<LONG>((cursor.y - desktopY) * 65535.0 / MAX(1, desktopH - 1));
			events[0].mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
			const bool click = triggerPressed && !openingOverlay && !m_menuClickWindow;
			events[1].type = INPUT_MOUSE;
			events[1].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
			const UINT count = click ? 2 : 1;
			const UINT sent = SendInput(count, events, sizeof(INPUT));
			if (click && sent == 2)
				m_menuClickWindow = window;
			if (sent == count)
			{
				m_pointerWarning = false;
				vgui::input()->SetCursorPos(x, y);
			}
			else if (!m_pointerWarning)
			{
				m_pointerWarning = true;
				Warning("[EZ2VR] Menu SendInput inserted %u/%u events (Win32 %lu).\n", sent, count, GetLastError());
			}
		}
		else
		{
			if (!m_pointerWarning)
			{
				m_pointerWarning = true;
				Warning("[EZ2VR] Menu cursor conversion failed or the game window is obstructed (Win32 %lu).\n", GetLastError());
			}
			ReleaseMenuClick();
		}
	}
	else if (hit)
	{
		if (!m_pointerWarning)
		{
			m_pointerWarning = true;
			Warning("[EZ2VR] Could not read menu client dimensions (Win32 %lu).\n", GetLastError());
		}
		ReleaseMenuClick();
	}

	if (!triggerHeld || !hit)
		ReleaseMenuClick();
}

void CVRManager::Shutdown()
{
	ReleaseMenuClick();
	ReleaseHandModels();
	if (m_connected)
	{
		SetMenuOverlayMode(EZ2VR_MENU_HIDDEN);
		m_setAutoSubmitBackbuffer(0);
	}
}

bool CVRManager::SuppressMenuInput(CUserCmd& cmd) const
{
	if (!IsEnabled())
		return false;

	if (IsMenuVisible() || engine->IsPaused())
	{
		cmd.forwardmove = cmd.sidemove = cmd.upmove = 0.0f;
		cmd.buttons &= ~(IN_ATTACK | IN_ATTACK2 | IN_FORWARD | IN_BACK | IN_MOVELEFT
			| IN_MOVERIGHT | IN_JUMP | IN_DUCK | IN_SPEED | IN_USE | IN_RELOAD);
		return true;
	}

	if (m_blockFire || m_menuClickWindow)
		cmd.buttons &= ~IN_ATTACK;
	return false;
}

void CVRManager::ApplyControllerInput(CUserCmd& cmd, float frameTime, bool active)
{
	if (SuppressMenuInput(cmd) || !IsEnabled())
	{
		m_gameplayInputActive = false;
		return;
	}

	EZ2VR_InputState state = {};
	if (!active || !m_getInputState(&state) || !state.inputActive)
	{
		m_gameplayInputActive = false;
		return;
	}

	const float deadzone = ez2vr_stick_deadzone.GetFloat();
	const bool jump = state.turnY > 0.7f || (state.buttons & EZ2VR_JUMP);
	const bool crouch = state.turnY < -0.7f || (state.buttons & EZ2VR_CROUCH);
	if (!m_gameplayInputActive)
	{
		m_gameplayInputActive = true;
		m_snapLatched = fabsf(state.turnX) >= 0.3f;
		m_jumpHeld = jump;
		m_crouchHeld = crouch;
		m_gameplayButtons = state.buttons;
	}

	if (fabsf(state.turnX) < 0.3f)
		m_snapLatched = false;
	if (ez2vr_turn_mode.GetInt() == 1)
	{
		if (fabsf(state.turnX) > deadzone)
			m_turnYaw -= state.turnX * ez2vr_smooth_turn_speed.GetFloat() * frameTime;
	}
	else if (!m_snapLatched && fabsf(state.turnX) > 0.65f)
	{
		m_turnYaw -= state.turnX > 0.0f ? ez2vr_snap_turn_angle.GetFloat() : -ez2vr_snap_turn_angle.GetFloat();
		m_snapLatched = true;
	}
	m_snapLatched |= fabsf(state.turnX) > 0.65f;
	m_turnYaw = AngleNormalize(m_turnYaw);

	const float magnitude = std::hypot(state.moveX, state.moveY);
	if (magnitude > deadzone)
	{
		float moveYaw = m_hasTrackedView ? m_locomotionYaw : cmd.viewangles.y;
		if (ez2vr_move_mode.GetInt() == 1 && m_handValid[0])
		{
			QAngle handAngles;
			MatrixAngles(m_handWorld[0], handAngles);
			moveYaw = handAngles.y;
		}
		const float delta = DEG2RAD(moveYaw + AngleDiff(m_turnYaw, m_appliedTurnYaw) - cmd.viewangles.y);
		const float cosYaw = cosf(delta), sinYaw = sinf(delta);
		const float speed = cl_forwardspeed.GetFloat() *
			(Minimum(magnitude, 1.0f) - deadzone) / ((1.0f - deadzone) * magnitude);
		cmd.forwardmove += (state.moveY * cosYaw + state.moveX * sinYaw) * speed;
		cmd.sidemove += (state.moveX * cosYaw - state.moveY * sinYaw) * speed;
	}

	if (jump && !m_jumpHeld)
		cmd.buttons |= IN_JUMP;
	if (crouch && !m_crouchHeld)
		m_crouched = !m_crouched;
	m_jumpHeld = jump;
	m_crouchHeld = crouch;
	if (m_crouched)
		cmd.buttons |= IN_DUCK;

	if ((state.buttons & EZ2VR_FIRE) && !m_blockFire && !m_menuClickWindow)
		cmd.buttons |= IN_ATTACK;
	if (state.buttons & EZ2VR_ALT_FIRE)
		cmd.buttons |= IN_ATTACK2;
	if (state.buttons & EZ2VR_USE)
		cmd.buttons |= IN_USE;
	if (state.buttons & EZ2VR_RELOAD)
		cmd.buttons |= IN_RELOAD;
	if (state.buttons & EZ2VR_SPRINT)
		cmd.buttons |= IN_SPEED;

	const uint32 pressed = state.buttons & ~m_gameplayButtons;
	m_gameplayButtons = state.buttons;
	if (pressed & EZ2VR_FLASHLIGHT)
		engine->ClientCmd_Unrestricted("impulse 100");
	if (pressed & EZ2VR_WEAPON_NEXT)
		engine->ClientCmd_Unrestricted("invnext");
}

void CVRManager::ReleaseHandModels()
{
	for (int hand = 0; hand < 2; ++hand)
	{
		if (C_BaseAnimating* entity = m_handModels[hand].Get())
			entity->Release();
		m_handModels[hand] = nullptr;
	}
	m_handModelIndex.Set(-1);
	m_handModelName.Clear();
	m_handModelFailed = false;
}

void CVRManager::UpdateHandModels()
{
	const char* name = ez2vr_hand_debug_model.GetString();
	if (!ez2vr_hand_debug.GetBool() || !*name)
	{
		if (!m_handModelName.IsEmpty())
			ReleaseHandModels();
		return;
	}
	if (Q_stricmp(m_handModelName.Get(), name))
	{
		ReleaseHandModels();
		m_handModelName = name;
		const int index = filesystem->FileExists(name, "GAME") ? modelinfo->RegisterDynamicModel(name, true) : -1;
		m_handModelIndex.Set(index);
	}

	const int index = m_handModelIndex.Get();
	if (m_handModelFailed || (IsDynamicModelIndex(index) && modelinfo->IsDynamicModelLoading(index)))
		return;

	MDLCACHE_CRITICAL_SECTION();
	const model_t* model = index != -1 ? modelinfo->GetModel(index) : nullptr;
	if (!model || !modelinfo->GetStudiomodel(model))
	{
		m_handModelFailed = true;
		Warning("[EZ2VR] Could not load hand debug model '%s'; drawing boxes and axes.\n", name);
		return;
	}

	for (int hand = 0; hand < 2; ++hand)
	{
		if (!m_handValid[hand])
			continue;
		C_BaseAnimating* entity = m_handModels[hand].Get();
		if (!entity)
		{
			entity = new C_BaseAnimating;
			if (!entity->InitializeAsClientEntityByIndex(index, RENDER_GROUP_OTHER))
			{
				entity->Release();
				m_handModelFailed = true;
				Warning("[EZ2VR] Could not initialize hand debug model '%s'.\n", name);
				return;
			}
			entity->AddEffects(EF_NODRAW);
			entity->DontRecordInTools();
			entity->SetSequence(0);
			m_handModels[hand] = entity;
		}
		Vector origin;
		QAngle angles;
		MatrixAngles(m_handWorld[hand], angles, origin);
		entity->SetAbsOrigin(origin);
		entity->SetAbsAngles(angles);
		const float scale = ez2vr_hand_debug_scale.GetFloat();
		if (entity->GetModelScale() != scale)
			entity->SetModelScale(scale);
		entity->InvalidateBoneCache();
	}
}

void CVRManager::DrawHandDebug()
{
	if (!m_bRenderingVREye || !ez2vr_hand_debug.GetBool())
		return;

	C_BaseAnimating::AutoAllowBoneAccess boneAccess(true, false);
	const Color axisColors[] = { Color(255, 0, 0, 255), Color(0, 255, 0, 255), Color(0, 96, 255, 255) };
	for (int hand = 0; hand < 2; ++hand)
	{
		if (!m_handValid[hand])
			continue;
		const auto& transform = m_handWorld[hand];
		Vector origin;
		QAngle angles;
		MatrixAngles(transform, angles, origin);
		C_BaseAnimating* entity = m_handModels[hand].Get();
		if (!entity || !entity->DrawModel(STUDIO_RENDER))
		{
			const float s = ez2vr_hand_debug_scale.GetFloat();
			RenderBox(origin, angles, Vector(-s, -s, -s), Vector(s, s, s), Color(96, 96, 96, 255), true);
		}
		for (int axis = 0; axis < 3; ++axis)
		{
			Vector direction;
			MatrixGetColumn(transform, axis, direction);
			RenderLine(origin, origin + direction * 6.0f, axisColors[axis], true);
		}
	}
}

bool CVRManager::IsStereoRenderActive()
{
	return IsEnabled() && !m_bRenderingVREye
		&& HasWorldScene()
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

	const float scale = Minimum(Maximum(0.5f, Minimum(ez2vr_res_scale.GetFloat(), 1.5f)),
		1600.0f / Maximum(recommendedWidth, recommendedHeight));
	width = Maximum(1u, static_cast<uint32>(floorf(recommendedWidth * scale + 0.5f)));
	height = Maximum(1u, static_cast<uint32>(floorf(recommendedHeight * scale + 0.5f)));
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
	if (!HasWorldScene())
		return;

	const bool backgroundMap = engine->IsLevelMainMenuBackground();
	if (backgroundMap)
		view.angles.x = view.angles.z = 0.0f;

	m_cameraOrigin = view.origin;
	m_cameraAngles = view.angles;
	m_headOrigin = view.origin;
	m_headAngles = view.angles;
	m_appliedTurnYaw = backgroundMap ? 0.0f : m_turnYaw;
	float bodyYaw = m_cameraAngles.y;
	C_BasePlayer* player = C_BasePlayer::GetLocalPlayer();
	if (!backgroundMap && player && !player->IsObserver() && !player->GetVehicle() && render->GetViewEntity() == player->entindex())
	{
		QAngle bodyAngles;
		engine->GetViewAngles(bodyAngles);
		bodyYaw = bodyAngles.y; // CalcPlayerView includes punch; tracking must not.
	}
	m_playspaceAngles = QAngle(0.0f, bodyYaw + m_appliedTurnYaw, 0.0f);
	m_locomotionYaw = m_playspaceAngles.y;
	m_hasTrackedView = true;
	m_handValid[0] = m_handValid[1] = false;
	AngleMatrix(view.angles, view.origin, m_headWorldMatrix);
	const bool posesReady = m_waitGetPoses && m_waitGetPoses() != 0;
	if (!posesReady && !m_poseWaitFailedLogged)
	{
		Warning("[EZ2VR] WaitGetPoses failed; this frame has no valid Source pose ticket for stereo submission.\n");
		m_poseWaitFailedLogged = true;
	}
	else if (posesReady)
	{
		m_poseWaitFailedLogged = false;
	}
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
	const bool applyHeadPose = ez2vr_apply_hmd_pose.GetBool();
	if (applyHeadPose && m_poseDeltaLogFrames)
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
	if (applyHeadPose && !m_hasReferencePose)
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
	const Vector referencePosition = m_hasReferencePose
		? Vector(m_referencePosition[0], m_referencePosition[1], m_referencePosition[2])
		: Vector(sourcePose[0][3], sourcePose[1][3], sourcePose[2][3]);
	const float referenceYaw = m_hasReferencePose ? m_referenceYaw : sourcePoseAngles.y;
	AngleMatrix(QAngle(0.0f, referenceYaw, 0.0f), referencePosition, referenceYawMatrix);
	matrix3x4_t worldToReference;
	MatrixInvert(referenceYawMatrix, worldToReference);
	matrix3x4_t matHmdRelative;
	ConcatTransforms(worldToReference, sourcePose, matHmdRelative);

	matrix3x4_t matPlayspace;
	AngleMatrix(m_playspaceAngles, m_cameraOrigin, matPlayspace);
	for (int hand = 0; hand < 2; ++hand)
	{
		float rawHand[12] = {};
		int validHand = 0;
		if (!m_getControllerPose(hand, rawHand, &validHand) || !validHand)
			continue;
		matrix3x4_t sourceHand, relativeHand;
		ConvertOpenVRToSource(rawHand, sourceHand);
		ConcatTransforms(worldToReference, sourceHand, relativeHand);
		ConcatTransforms(matPlayspace, relativeHand, m_handWorld[hand]);
		m_handValid[hand] = true;
	}
	if (!IsMainMenu())
		UpdateHandModels();

	if (!applyHeadPose)
	{
		QAngle relativeAngles;
		MatrixAngles(matHmdRelative, relativeAngles);
		m_locomotionYaw = m_playspaceAngles.y + relativeAngles.y;
		return;
	}
	ConcatTransforms(matPlayspace, matHmdRelative, m_headWorldMatrix);
	MatrixAngles(m_headWorldMatrix, m_headAngles, m_headOrigin);
	m_locomotionYaw = m_headAngles.y;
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

	// The builder uses 1/span, so its bounds must be half the optical tangents.
	view.fov = RAD2DEG(2.0f * atanf(maxX));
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
	m_hasTrackedView = false;
	m_handValid[0] = m_handValid[1] = false;
	m_crouched = false;
	m_turnYaw = m_appliedTurnYaw = 0.0f;
	m_gameplayInputActive = false;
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
	if (WantsSoftwareCursor())
		m_setMenuOverlayMode(m_menuOverlayMode, 1);
	Msg("[EZ2VR] Recentered HMD to current view yaw.\n");
}

void CVRManager::DebugPose() const
{
	uint32 width = 0, height = 0;
	GetEyeRenderTargetSize(width, height);
	Msg("[EZ2VR] Eye RT=%ux%u frame=%.3f ms FPS=%.1f (engine absolute frame time)\n",
		width, height, gpGlobals->absoluteframetime * 1000.0f,
		gpGlobals->absoluteframetime > 0.0f ? 1.0f / gpGlobals->absoluteframetime : 0.0f);
	Msg("[EZ2VR] menuVisible=%d overlay=%d hit=%d u=%.6f v=%.6f px=%d py=%d menuClick=%d injectedDown=%d\n",
		IsMenuVisible() ? 1 : 0, WantsSoftwareCursor() ? 1 : 0, m_menuPointerHit,
		m_menuPointerU, m_menuPointerV, m_menuClickX, m_menuClickY,
		m_menuClickHeld ? 1 : 0, m_menuClickWindow ? 1 : 0);
	EZ2VR_InputState state = {};
	if (m_getInputState && m_getInputState(&state))
		Msg("[EZ2VR] Input active=%d move=(%.3f, %.3f) turn=(%.3f, %.3f) triggers=(%.3f, %.3f) buttons=0x%08x\n",
			state.inputActive, state.moveX, state.moveY, state.turnX, state.turnY,
			state.leftTrigger, state.rightTrigger, state.buttons);
	for (int hand = 0; hand < 2; ++hand)
	{
		float pose[12] = {};
		int valid = 0;
		if (m_getControllerPose)
			m_getControllerPose(hand, pose, &valid);
		const char* name = hand == 0 ? "Left" : "Right";
		if (valid && m_handValid[hand])
		{
			Vector origin;
			QAngle angles;
			MatrixAngles(m_handWorld[hand], angles, origin);
			Msg("[EZ2VR] %s hand valid=1 world origin=(%.3f, %.3f, %.3f) angles=(%.3f, %.3f, %.3f)\n",
				name, origin.x, origin.y, origin.z, angles.x, angles.y, angles.z);
		}
		else
			Msg("[EZ2VR] %s hand valid=%d; world pose unavailable.\n", name, valid);
	}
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
				if (queried && right > left && bottom > top)
				{
					VMatrix worldToView, projection, worldToProjection, worldToPixels;
					render->GetMatricesForView(eyeView, &worldToView, &projection, &worldToProjection, &worldToPixels);
					const float target[4] = { 2.0f / (right - left), (right + left) / (right - left),
						2.0f / (bottom - top), (bottom + top) / (bottom - top) };
					const float actual[4] = { projection[0][0], projection[0][2], projection[1][1], projection[1][2] };
					float maxError = 0.0f;
					for (int term = 0; term < 4; ++term)
						maxError = Maximum(maxError, fabsf(actual[term] - target[term]));
					Msg("[EZ2VR] Engine projection eye=%d P00/P02/P11/P12 actual=(%.9g %.9g %.9g %.9g) "
						"target=(%.9g %.9g %.9g %.9g) maxError=%.9g %s fov=%.9g aspect=%.9g\n",
						eye, actual[0], actual[1], actual[2], actual[3],
						target[0], target[1], target[2], target[3], maxError,
						maxError < 0.001f ? "MATCH" : "MISMATCH", eyeView.fov, eyeView.m_flAspectRatio);
				}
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

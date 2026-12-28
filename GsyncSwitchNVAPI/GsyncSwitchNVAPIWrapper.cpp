// GsyncSwitchNVAPI.dll: a small C interface for the tray app and the command line tool. It uses NVAPI for
// everything but HDR, which it switches through Windows: the NVIDIA driver can accept an HDR change
// without making it.
//
// Two groups of functions are exported:
//
// - NVAPIWrapperGet* / NVAPIWrapperSet* return a status: 0 when the call worked, otherwise an error code
//   that NVAPIWrapperGetErrorMessage turns into text. The command line tool uses these.
//
// - NVAPIWrapperSwitch*(doSwitch) return a state: 1 for on, 0 for off. With doSwitch false they only
//   report the state and change nothing. The tray app uses these.

#include <Windows.h>
#include <string.h>
#include <vector>
#include "nvapi.h"
#include "NvApiDriverSettings.h"

#define GSYNCSWITCH_API extern "C" __declspec(dllexport)

// NVAPI error codes are all negative, so our own error codes and those from Windows can't clash with them.
enum {
	ERROR_NO_HDR_DISPLAY = 1,
	ERROR_BAD_VALUE = 2,
	ERROR_WINDOWS = 0x10000,	// Added to an error code from Windows
};

enum {
	VSYNC_OFF = 0,
	VSYNC_ON = 1,
	VSYNC_APP_CONTROLLED = 2,
	VSYNC_OTHER = 3,	// Only returned by NVAPIWrapperGetVsync
	VSYNC_RESTORE = 4,	// Only accepted by NVAPIWrapperSetVsync: the mode before V-Sync was turned off
};

enum { HDR_OFF = 0, HDR_ON = 1, HDR_MIXED = 2 };

namespace {

	// The mode a setting had before it was turned off, so that turning it back on doesn't lose it.
	// This must not be the tray app's own key (SOFTWARE\GsyncSwitch): the tray app takes the existence
	// of that key to mean that its configuration has been saved there.
	const wchar_t* const MEMORY_KEY = L"SOFTWARE\\GsyncSwitchNVAPI";
	const wchar_t* const LAST_GSYNC_MODE = L"LastGsyncMode";
	const wchar_t* const LAST_VSYNC_MODE = L"LastVsyncMode";

	void Remember(const wchar_t* name, NvU32 value) {
		DWORD data = value;
		RegSetKeyValueW(HKEY_CURRENT_USER, MEMORY_KEY, name, REG_DWORD, &data, sizeof(data));
	}

	NvU32 Recall(const wchar_t* name, NvU32 fallback) {
		DWORD data = 0;
		DWORD size = sizeof(data);
		LONG result = RegGetValueW(HKEY_CURRENT_USER, MEMORY_KEY, name, RRF_RT_REG_DWORD, NULL, &data, &size);
		return result == ERROR_SUCCESS ? (NvU32)data : fallback;
	}

	// Loads NVAPI, and unloads it when it goes out of scope.
	class NvApi {
	public:
		NvApi() : status(NvAPI_Initialize()) {}
		~NvApi() { if (status == NVAPI_OK) NvAPI_Unload(); }
		NvApi(const NvApi&) = delete;
		NvApi& operator=(const NvApi&) = delete;

		const NvAPI_Status status;
	};

	// An open session on the base profile, which holds the global 3D settings.
	class BaseProfile {
	public:
		BaseProfile() : status(api.status) {
			if (status == NVAPI_OK) status = NvAPI_DRS_CreateSession(&session);
			if (status == NVAPI_OK) status = NvAPI_DRS_LoadSettings(session);
			if (status == NVAPI_OK) status = NvAPI_DRS_GetBaseProfile(session, &profile);
		}
		~BaseProfile() { if (session) NvAPI_DRS_DestroySession(session); }
		BaseProfile(const BaseProfile&) = delete;
		BaseProfile& operator=(const BaseProfile&) = delete;

		// A setting that has never been changed may be missing, which means it has its default value.
		NvAPI_Status Read(NvU32 id, NvU32 defaultValue, NvU32* value) {
			if (status != NVAPI_OK) return status;
			NVDRS_SETTING setting = { 0 };
			setting.version = NVDRS_SETTING_VER;
			NvAPI_Status result = NvAPI_DRS_GetSetting(session, profile, id, &setting);
			if (result == NVAPI_SETTING_NOT_FOUND) {
				*value = defaultValue;
				return NVAPI_OK;
			}
			if (result == NVAPI_OK) *value = setting.u32CurrentValue;
			return result;
		}

		NvAPI_Status Write(NvU32 id, NvU32 value) {
			if (status != NVAPI_OK) return status;
			NVDRS_SETTING setting = { 0 };
			setting.version = NVDRS_SETTING_VER;
			setting.settingId = id;
			setting.settingType = NVDRS_DWORD_TYPE;
			setting.u32CurrentValue = value;
			NvAPI_Status result = NvAPI_DRS_SetSetting(session, profile, &setting);
			return result == NVAPI_OK ? NvAPI_DRS_SaveSettings(session) : result;
		}

	private:
		// Declared first: status is initialised from it, and it must outlive the session.
		NvApi api;
		NvAPI_Status status;
		NvDRSSessionHandle session = 0;
		NvDRSProfileHandle profile = 0;
	};

	int VsyncStateFromMode(NvU32 mode) {
		switch (mode) {
		case VSYNCMODE_FORCEOFF: return VSYNC_OFF;
		case VSYNCMODE_FORCEON: return VSYNC_ON;
		case VSYNCMODE_PASSIVE: return VSYNC_APP_CONTROLLED;
		default: return VSYNC_OTHER;
		}
	}

	struct HdrDisplay {
		LUID adapter;
		UINT32 target;
		bool on;
		bool hasHdrState;	// Windows 11 24H2 and later have a call of their own for HDR
	};

	template <typename Packet>
	Packet MakePacket(DISPLAYCONFIG_DEVICE_INFO_TYPE type, LUID adapter, UINT32 target) {
		Packet packet = {};
		packet.header.type = type;
		packet.header.size = sizeof(packet);
		packet.header.adapterId = adapter;
		packet.header.id = target;
		return packet;
	}

	int FromWindows(LONG error) {
		return error == ERROR_SUCCESS ? 0 : ERROR_WINDOWS + (int)error;
	}

	// Finds every active display that supports HDR.
	int FindHdrDisplays(std::vector<HdrDisplay>& found) {
		std::vector<DISPLAYCONFIG_PATH_INFO> paths;
		std::vector<DISPLAYCONFIG_MODE_INFO> modes;
		UINT32 pathCount = 0;
		UINT32 modeCount = 0;
		LONG error;
		do {
			// A display can be plugged in between the two calls, and then the buffers are too small.
			error = GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount);
			if (error != ERROR_SUCCESS) return FromWindows(error);
			paths.resize(pathCount);
			modes.resize(modeCount);
			error = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), NULL);
		} while (error == ERROR_INSUFFICIENT_BUFFER);
		if (error != ERROR_SUCCESS) return FromWindows(error);

		for (UINT32 i = 0; i < pathCount; i++) {
			HdrDisplay display = {};
			display.adapter = paths[i].targetInfo.adapterId;
			display.target = paths[i].targetInfo.id;

			auto info2 = MakePacket<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO_2>(
				DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO_2, display.adapter, display.target);
			if (DisplayConfigGetDeviceInfo(&info2.header) == ERROR_SUCCESS) {
				if (!info2.highDynamicRangeSupported) continue;
				display.hasHdrState = true;
				display.on = info2.activeColorMode == DISPLAYCONFIG_ADVANCED_COLOR_MODE_HDR;
			}
			else {
				auto info = MakePacket<DISPLAYCONFIG_GET_ADVANCED_COLOR_INFO>(
					DISPLAYCONFIG_DEVICE_INFO_GET_ADVANCED_COLOR_INFO, display.adapter, display.target);
				error = DisplayConfigGetDeviceInfo(&info.header);
				if (error != ERROR_SUCCESS) return FromWindows(error);
				if (!info.advancedColorSupported) continue;
				// wideColorEnforced means automatic colour management of an SDR display, which isn't HDR.
				display.on = info.advancedColorEnabled && !info.wideColorEnforced;
			}
			found.push_back(display);
		}
		return 0;
	}

	int SwitchHdrDisplay(const HdrDisplay& display, bool on) {
		if (display.hasHdrState) {
			auto state = MakePacket<DISPLAYCONFIG_SET_HDR_STATE>(
				DISPLAYCONFIG_DEVICE_INFO_SET_HDR_STATE, display.adapter, display.target);
			state.enableHdr = on;
			return FromWindows(DisplayConfigSetDeviceInfo(&state.header));
		}
		auto state = MakePacket<DISPLAYCONFIG_SET_ADVANCED_COLOR_STATE>(
			DISPLAYCONFIG_DEVICE_INFO_SET_ADVANCED_COLOR_STATE, display.adapter, display.target);
		state.enableAdvancedColor = on;
		return FromWindows(DisplayConfigSetDeviceInfo(&state.header));
	}

}

GSYNCSWITCH_API void NVAPIWrapperGetErrorMessage(int status, char* message, int size) {
	char text[256] = { 0 };
	if (status == ERROR_NO_HDR_DISPLAY)
		strncpy_s(text, "no active display supports HDR", _TRUNCATE);
	else if (status == ERROR_BAD_VALUE)
		strncpy_s(text, "the value is out of range", _TRUNCATE);
	else if (status >= ERROR_WINDOWS)
		FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS | FORMAT_MESSAGE_MAX_WIDTH_MASK,
			NULL, status - ERROR_WINDOWS, 0, text, sizeof(text), NULL);
	else
		NvAPI_GetErrorMessage((NvAPI_Status)status, text);
	strncpy_s(message, size, text, _TRUNCATE);
}

// G-Sync. mode: 0 is off, 1 is full screen only, 2 is full screen and windowed.
GSYNCSWITCH_API int NVAPIWrapperGetGsync(int* mode) {
	NvU32 value = 0;
	BaseProfile profile;
	NvAPI_Status status = profile.Read(VRR_MODE_ID, VRR_MODE_DEFAULT, &value);
	*mode = (int)value;
	return status;
}

// Turning G-Sync on leaves the mode alone if it is already on, and otherwise goes back to the mode in use
// before this DLL turned it off.
GSYNCSWITCH_API int NVAPIWrapperSetGsync(int on) {
	NvU32 current = 0;
	BaseProfile profile;
	NvAPI_Status status = profile.Read(VRR_MODE_ID, VRR_MODE_DEFAULT, &current);
	if (status != NVAPI_OK) return status;
	if ((on != 0) == (current != VRR_MODE_DISABLED)) return NVAPI_OK;

	if (!on) {
		Remember(LAST_GSYNC_MODE, current);
		return profile.Write(VRR_MODE_ID, VRR_MODE_DISABLED);
	}
	NvU32 mode = Recall(LAST_GSYNC_MODE, VRR_MODE_DEFAULT);
	if (mode != VRR_MODE_FULLSCREEN_ONLY && mode != VRR_MODE_FULLSCREEN_AND_WINDOWED) mode = VRR_MODE_DEFAULT;
	return profile.Write(VRR_MODE_ID, mode);
}

// V-Sync. state is one of the VSYNC_ values.
GSYNCSWITCH_API int NVAPIWrapperGetVsync(int* state) {
	NvU32 mode = VSYNCMODE_DEFAULT;
	BaseProfile profile;
	NvAPI_Status status = profile.Read(VSYNCMODE_ID, VSYNCMODE_DEFAULT, &mode);
	*state = VsyncStateFromMode(mode);
	return status;
}

GSYNCSWITCH_API int NVAPIWrapperSetVsync(int state) {
	NvU32 current = 0;
	BaseProfile profile;
	NvAPI_Status status = profile.Read(VSYNCMODE_ID, VSYNCMODE_DEFAULT, &current);
	if (status != NVAPI_OK) return status;

	NvU32 mode;
	switch (state) {
	case VSYNC_OFF: mode = VSYNCMODE_FORCEOFF; break;
	case VSYNC_ON: mode = VSYNCMODE_FORCEON; break;
	case VSYNC_APP_CONTROLLED: mode = VSYNCMODE_PASSIVE; break;
	case VSYNC_RESTORE:
		if (current != VSYNCMODE_FORCEOFF) return NVAPI_OK;
		mode = Recall(LAST_VSYNC_MODE, VSYNCMODE_FORCEON);
		break;
	default: return ERROR_BAD_VALUE;
	}
	if (mode == current) return NVAPI_OK;
	if (mode == VSYNCMODE_FORCEOFF) Remember(LAST_VSYNC_MODE, current);
	return profile.Write(VSYNCMODE_ID, mode);
}

// Frame limiter. fps: 0 is off.
GSYNCSWITCH_API int NVAPIWrapperGetFrameLimiter(int* fps) {
	NvU32 value = 0;
	BaseProfile profile;
	NvAPI_Status status = profile.Read(FRL_FPS_ID, FRL_FPS_DEFAULT, &value);
	*fps = (int)value;
	return status;
}

GSYNCSWITCH_API int NVAPIWrapperSetFrameLimiter(int fps) {
	if (fps < 0 || fps > FRL_FPS_MAX) return ERROR_BAD_VALUE;
	BaseProfile profile;
	return profile.Write(FRL_FPS_ID, (NvU32)fps);
}

// HDR. state is one of the HDR_ values, across all active displays that support HDR.
GSYNCSWITCH_API int NVAPIWrapperGetHDR(int* state) {
	*state = HDR_OFF;
	std::vector<HdrDisplay> displays;
	int status = FindHdrDisplays(displays);
	if (status != 0) return status;
	if (displays.empty()) return ERROR_NO_HDR_DISPLAY;

	size_t on = 0;
	for (const HdrDisplay& display : displays)
		if (display.on) on++;
	*state = on == 0 ? HDR_OFF : on == displays.size() ? HDR_ON : HDR_MIXED;
	return 0;
}

// Puts every active display that supports HDR in the same state. If one fails, the others are still tried,
// and the first error is returned.
GSYNCSWITCH_API int NVAPIWrapperSetHDR(int on) {
	std::vector<HdrDisplay> displays;
	int status = FindHdrDisplays(displays);
	if (status != 0) return status;
	if (displays.empty()) return ERROR_NO_HDR_DISPLAY;

	int firstError = 0;
	for (const HdrDisplay& display : displays) {
		if (display.on == (on != 0)) continue;
		status = SwitchHdrDisplay(display, on != 0);
		if (firstError == 0) firstError = status;
	}
	return firstError;
}

GSYNCSWITCH_API int NVAPIWrapperSwitchGsync(bool doSwitch) {
	int mode = 0;
	if (NVAPIWrapperGetGsync(&mode) != NVAPI_OK) return 0;
	int on = mode != 0;
	if (doSwitch && NVAPIWrapperSetGsync(!on) == NVAPI_OK) on = !on;
	return on;
}

GSYNCSWITCH_API int NVAPIWrapperSwitchVsync(bool doSwitch) {
	int state = VSYNC_OFF;
	if (NVAPIWrapperGetVsync(&state) != NVAPI_OK) return 0;
	int on = state != VSYNC_OFF;
	if (doSwitch && NVAPIWrapperSetVsync(on ? VSYNC_OFF : VSYNC_RESTORE) == NVAPI_OK) on = !on;
	return on;
}

GSYNCSWITCH_API int NVAPIWrapperSwitchFrameLimiter(bool doSwitch, int maxFPS) {
	int fps = 0;
	if (NVAPIWrapperGetFrameLimiter(&fps) != NVAPI_OK) return 0;
	int on = fps != 0;
	if (doSwitch && NVAPIWrapperSetFrameLimiter(on ? 0 : maxFPS) == NVAPI_OK) on = !on && maxFPS != 0;
	return on;
}

// If any display has HDR on, HDR counts as on, so switching turns it off everywhere.
GSYNCSWITCH_API int NVAPIWrapperSwitchHDR(bool doSwitch) {
	int state = HDR_OFF;
	if (NVAPIWrapperGetHDR(&state) != NVAPI_OK) return 0;
	int on = state != HDR_OFF;
	if (!doSwitch) return on;
	// Return the state asked for even if this fails: the tray app compares it with the real state
	// afterwards, and falls back to the Windows HDR shortcut when they differ.
	NVAPIWrapperSetHDR(!on);
	return !on;
}

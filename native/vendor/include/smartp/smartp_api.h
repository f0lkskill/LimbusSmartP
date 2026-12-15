#pragma once

// SmartP v2 Public C Export ABI
// Zero third-party dependencies. Clean-room MIT implementation.

#ifdef _WIN32
#  ifdef SMARTP_EXPORTS
#    define SMARTP_API __declspec(dllexport)
#  else
#    define SMARTP_API __declspec(dllimport)
#  endif
#  define SMARTP_CALL __cdecl
#else
#  define SMARTP_API
#  define SMARTP_CALL
#endif

#ifdef __cplusplus
extern "C" {
#endif

// Verification ping export used by SmartP.Injector.exe --verify-export SmartPPing.
// Always returns 0x5350494D ('SPIM').
SMARTP_API unsigned int SMARTP_CALL SmartPPing(void);

// Returns 1 if fail-closed self-check passed and hooks are installed, 0 otherwise.
SMARTP_API int SMARTP_CALL SmartPIsReady(void);

// Master toggle accessors (thread-safe).
SMARTP_API int SMARTP_CALL SmartPGetMasterEnabled(void);
SMARTP_API void SMARTP_CALL SmartPSetMasterEnabled(int enabled);

// One-click "All-Off = Native" control.
SMARTP_API void SMARTP_CALL SmartPDisableAll(void);

// Enable or disable a specific rule by canonical ID (e.g. "core.clash_first").
// Returns 1 if the rule ID was found and updated, 0 otherwise.
SMARTP_API int SMARTP_CALL SmartPSetRuleEnabled(const char* ruleId, int enabled);

// Returns the number of registered built-in rules.
SMARTP_API int SMARTP_CALL SmartPGetRuleCount(void);

// Overlay visibility controls.
SMARTP_API void SMARTP_CALL SmartPToggleOverlay(void);
SMARTP_API void SMARTP_CALL SmartPSetOverlayVisible(int visible);

// Returns a static/thread-safe UTF-8 diagnostic string describing the last self-check
// or bootstrap error (empty string if healthy).
SMARTP_API const char* SMARTP_CALL SmartPGetLastError(void);

#ifdef __cplusplus
}
#endif
